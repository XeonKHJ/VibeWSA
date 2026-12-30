#!/usr/bin/env python3
"""Windows Medium-Integrity WHP F5 acceptance runner:
1. Protocol v1.8 + wsa-ctl net status (host active-route DNS, VirtIO-Net status_acked, slirp DNS)
2. Active-route DNS self-healing & hot-switch across two distinct local UDP DNS servers
3. VirtIO-Net carrier link sync (VIRTIO_NET_F_STATUS): offline blocks traffic, online recovers automatically
4. Scoped Windows system proxy sync via AF_VSOCK 22357 + Settings.Global.HTTP_PROXY (127.0.0.1:18080)
   while preserving libslirp disable_access_to_host=true (zero host loopback leak to unallowlisted ports)
5. Zero ADB, Medium Integrity, zero MF codec imports, SELinux Enforcing, 0 wsa_bridge AVC denials
"""

from __future__ import annotations

import argparse
from collections import defaultdict
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
from whp_b2_runner import verify_sha256sums  # noqa: E402
from whp_c1_runner import prepare_sparse_disks  # noqa: E402
from whp_c2_runner import verify_medium_integrity_and_no_adb  # noqa: E402
from whp_e1_runner import audit_pe_no_mf_codec_imports  # noqa: E402
from whp_f3_runner import count_processes, run_ctl  # noqa: E402


def get_host_lan_ip() -> str:
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 53))
        ip = s.getsockname()[0]
    finally:
        s.close()
    if not ip or ip.startswith("127."):
        raise RuntimeError(f"Could not determine non-loopback host IPv4 address: {ip!r}")
    return ip


class LocalHttpProbeServer:
    """Host HTTP server bound on 0.0.0.0:<ephemeral> recording hits per path."""

    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.hits: dict[str, int] = defaultdict(int)
        parent = self

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self) -> None:  # noqa: N802
                with parent.lock:
                    parent.hits[self.path] += 1
                body = f"WSA_F5_HTTP_OK:{self.path}".encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/plain")
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, fmt: str, *args: object) -> None:
                pass

        self.server = ThreadingHTTPServer(("0.0.0.0", 0), Handler)
        self.port = int(self.server.server_address[1])
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def hit_count(self, path: str) -> int:
        with self.lock:
            return int(self.hits.get(path, 0))

    def close(self) -> None:
        self.server.shutdown()
        self.server.server_close()


class LocalUdpDnsServer:
    """Minimal RFC 1035 UDP DNS responder bound on 127.0.0.1:<ephemeral>."""

    def __init__(self, records: dict[str, str]) -> None:
        self.records = {k.lower().rstrip("."): v for k, v in records.items()}
        self.lock = threading.Lock()
        self.queries: list[str] = []
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.settimeout(0.3)
        self.port = int(self.sock.getsockname()[1])
        self._stop = threading.Event()
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    @staticmethod
    def _parse_qname(packet: bytes, offset: int) -> tuple[str, int]:
        labels: list[str] = []
        while offset < len(packet):
            ln = packet[offset]
            offset += 1
            if ln == 0:
                break
            labels.append(packet[offset : offset + ln].decode("ascii", errors="replace"))
            offset += ln
        return ".".join(labels).lower(), offset

    def _build_reply(self, query: bytes) -> bytes | None:
        if len(query) < 12:
            return None
        txid, flags, qdcount, _, _, _ = struct.unpack("!HHHHHH", query[:12])
        if qdcount < 1:
            return None
        qname, end_qname = self._parse_qname(query, 12)
        if end_qname + 4 > len(query):
            return None
        qtype, qclass = struct.unpack("!HH", query[end_qname : end_qname + 4])
        question = query[12 : end_qname + 4]

        with self.lock:
            self.queries.append(qname)

        rd = flags & 0x0100
        ip = self.records.get(qname)
        if ip and qtype == 1 and qclass == 1:
            # Standard A-record response, TTL=1s so Android never caches stale entries
            resp_flags = 0x8000 | rd | 0x0080  # QR=1, RA=1, NOERROR
            header = struct.pack("!HHHHHH", txid, resp_flags, 1, 1, 0, 0)
            answer = struct.pack("!HHHLH", 0xC00C, 1, 1, 1, 4) + socket.inet_aton(ip)
            return header + question + answer

        if ip and qtype != 1:
            # NODATA (NOERROR, 0 answers) for AAAA queries so Android falls back to A immediately
            resp_flags = 0x8000 | rd | 0x0080
            header = struct.pack("!HHHHHH", txid, resp_flags, 1, 0, 0, 0)
            return header + question

        # NXDOMAIN
        resp_flags = 0x8000 | rd | 0x0080 | 3
        header = struct.pack("!HHHHHH", txid, resp_flags, 1, 0, 0, 0)
        return header + question

    def _serve(self) -> None:
        while not self._stop.is_set():
            try:
                data, addr = self.sock.recvfrom(4096)
            except socket.timeout:
                continue
            except OSError:
                break
            reply = self._build_reply(data)
            if reply:
                try:
                    self.sock.sendto(reply, addr)
                except OSError:
                    pass

    def query_count(self, hostname: str) -> int:
        target = hostname.lower().rstrip(".")
        with self.lock:
            return sum(1 for q in self.queries if q == target)

    def close(self) -> None:
        self._stop.set()
        try:
            self.sock.close()
        except OSError:
            pass


class LocalHttpProxyServer:
    """Loopback-only HTTP proxy server on 127.0.0.1:<ephemeral> for testing scoped AF_VSOCK 22357."""

    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.requests: list[str] = []
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(16)
        self.sock.settimeout(0.3)
        self.port = int(self.sock.getsockname()[1])
        self._stop = threading.Event()
        self.thread = threading.Thread(target=self._accept_loop, daemon=True)
        self.thread.start()

    def _accept_loop(self) -> None:
        while not self._stop.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            threading.Thread(target=self._handle_client, args=(conn,), daemon=True).start()

    def _handle_client(self, conn: socket.socket) -> None:
        try:
            conn.settimeout(5.0)
            data = b""
            while b"\r\n\r\n" not in data and len(data) < 16384:
                chunk = conn.recv(4096)
                if not chunk:
                    break
                data += chunk
            first_line = data.split(b"\r\n", 1)[0].decode("utf-8", errors="replace").strip()
            if first_line:
                with self.lock:
                    self.requests.append(first_line)
            body = b"WSA_F5_PROXY_PASS"
            resp = (
                b"HTTP/1.1 200 OK\r\n"
                b"Content-Type: text/plain\r\n"
                b"Content-Length: " + str(len(body)).encode("ascii") + b"\r\n"
                b"Connection: close\r\n\r\n" + body
            )
            conn.sendall(resp)
        except OSError:
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def matching_count(self, needle: str) -> int:
        with self.lock:
            return sum(1 for r in self.requests if needle in r)

    def close(self) -> None:
        self._stop.set()
        try:
            self.sock.close()
        except OSError:
            pass


class LoopbackCanaryServer:
    """Unallowlisted loopback TCP server proving guest cannot reach arbitrary host loopback ports."""

    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.connections = 0
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(8)
        self.sock.settimeout(0.3)
        self.port = int(self.sock.getsockname()[1])
        self._stop = threading.Event()
        self.thread = threading.Thread(target=self._accept_loop, daemon=True)
        self.thread.start()

    def _accept_loop(self) -> None:
        while not self._stop.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with self.lock:
                self.connections += 1
            try:
                conn.close()
            except OSError:
                pass

    def count(self) -> int:
        with self.lock:
            return self.connections

    def close(self) -> None:
        self._stop.set()
        try:
            self.sock.close()
        except OSError:
            pass


def run_guest_url_probe(
    ctl_exe: Path,
    daemon_pipe: str,
    url: str,
    wait_fn=None,
    wait_sec: float = 8.0,
) -> bool:
    resp = run_ctl(
        ctl_exe,
        daemon_pipe,
        [
            "launch",
            "org.wsa.probe.dex",
            "--activity",
            ".MainActivity",
            "--width",
            "480",
            "--height",
            "640",
            "--extra",
            f"network_url={url}",
            "--wait-frame",
        ],
        timeout=90.0,
    )
    if not resp.get("ok"):
        raise RuntimeError(f"launch WsaDexProbe for {url} failed: {resp}")
    win_id = int(resp["windowId"])
    hit = False
    try:
        deadline = time.time() + wait_sec
        while time.time() < deadline:
            if wait_fn is not None and wait_fn():
                hit = True
                break
            time.sleep(0.25)
    finally:
        try:
            run_ctl(ctl_exe, daemon_pipe, ["close", str(win_id)], timeout=30.0)
        except Exception:
            pass
    return hit


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-dir", required=True)
    parser.add_argument("--image-dir", required=True)
    parser.add_argument("--log-dir", required=True)
    parser.add_argument("--daemon-exe", required=True)
    parser.add_argument("--ctl-exe", required=True)
    parser.add_argument("--window-exe", required=True)
    parser.add_argument("--skip-sha-verify", action="store_true")
    parser.add_argument("--keep-work-disks", action="store_true")
    args = parser.parse_args()

    runtime_dir = Path(args.runtime_dir).resolve()
    image_dir = Path(args.image_dir).resolve()
    log_dir = Path(args.log_dir).resolve()
    daemon_exe = Path(args.daemon_exe).resolve()
    ctl_exe = Path(args.ctl_exe).resolve()
    window_exe = Path(args.window_exe).resolve()

    if log_dir.exists():
        shutil.rmtree(log_dir, ignore_errors=True)
    log_dir.mkdir(parents=True, exist_ok=True)

    verify_medium_integrity_and_no_adb()
    win_pe_imports = audit_pe_no_mf_codec_imports(window_exe)
    daemon_pe_imports = audit_pe_no_mf_codec_imports(daemon_exe)
    if not args.skip_sha_verify:
        verify_sha256sums(image_dir)

    dex_apk = image_dir / "apks" / "WsaDexProbe.apk"
    if not dex_apk.is_file():
        raise SystemExit(f"Missing WsaDexProbe.apk: {dex_apk}")

    lan_ip = get_host_lan_ip()
    http_srv = LocalHttpProbeServer()
    dns_a = LocalUdpDnsServer({"f5-route-a.wsa.local": lan_ip})
    dns_b = LocalUdpDnsServer({"f5-route-b.wsa.local": lan_ip})
    proxy_srv = LocalHttpProxyServer()
    canary_srv = LoopbackCanaryServer()
    print(
        f"[F5] Test servers: lan_ip={lan_ip} http={http_srv.port} "
        f"dnsA=127.0.0.1:{dns_a.port} dnsB=127.0.0.1:{dns_b.port} "
        f"proxy=127.0.0.1:{proxy_srv.port} canary=127.0.0.1:{canary_srv.port}",
        flush=True,
    )

    work_disk_dir = log_dir / "work-disks"
    prepare_sparse_disks(image_dir, work_disk_dir)

    daemon_pipe = rf"\\.\pipe\WsaDaemonF5_{uuid.uuid4().hex[:10]}"
    vm_log_dir = log_dir / "vm"
    vm_log_dir.mkdir(parents=True, exist_ok=True)

    daemon_stdout = open(log_dir / "wsa-daemon.stdout.log", "wb")
    daemon_stderr = open(log_dir / "wsa-daemon.stderr.log", "wb")

    daemon_cmd = [
        str(daemon_exe),
        "--runtime-dir", str(runtime_dir),
        "--image-dir", str(image_dir),
        "--disk-dir", str(work_disk_dir),
        "--log-dir", str(vm_log_dir),
        "--window-host", str(window_exe),
        "--daemon-pipe", daemon_pipe,
        "--cpus", "4",
        "--mem", "4096",
        "--idle-reclaim-seconds", "0",
        "--connect-wait-seconds", "180",
        "--console-pipe",
    ]
    print(f"[F5] Starting wsa-daemon: {' '.join(daemon_cmd)}", flush=True)
    boot_t0 = time.time()
    daemon_proc = subprocess.Popen(
        daemon_cmd,
        cwd=str(daemon_exe.parent),
        stdout=daemon_stdout,
        stderr=daemon_stderr,
    )

    results: dict[str, object] = {
        "token_integrity": "Medium(S-1-16-8192)",
        "adb_processes": 0,
        "window_pe_imports": len(win_pe_imports),
        "daemon_pe_imports": len(daemon_pe_imports),
        "pe_mf_codec_imports": 0,
        "host_lan_ip": lan_ip,
    }

    try:
        # 1. Wait for daemon ready + Protocol v1.8
        ready_status = None
        deadline = time.time() + 210.0
        while time.time() < deadline:
            if daemon_proc.poll() is not None:
                raise RuntimeError(f"wsa-daemon exited early with code {daemon_proc.returncode}")
            try:
                st = run_ctl(ctl_exe, daemon_pipe, ["status"], timeout=10.0)
                if st.get("ok") and st.get("ready"):
                    ready_status = st
                    break
            except Exception:
                pass
            time.sleep(1.0)
        if not ready_status:
            raise TimeoutError("Timed out waiting for wsa-daemon ready=true")

        boot_sec = round(time.time() - boot_t0, 2)
        proto_minor = int(ready_status["protocolMinor"])
        results["boot_sec"] = boot_sec
        results["protocol"] = f"1.{proto_minor}"
        print(f"[F5] Daemon ready in {boot_sec:.1f}s (protocol=1.{proto_minor})", flush=True)
        if proto_minor < 8:
            raise RuntimeError(f"Expected protocol >= 1.8, got 1.{proto_minor}")

        # 2. Query initial `wsa-ctl net status`
        net0 = run_ctl(ctl_exe, daemon_pipe, ["net", "status"], timeout=15.0)
        print(f"[F5] Initial net status: {json.dumps(net0)}", flush=True)
        vnet0 = net0.get("virtioNet", {})
        slirp0 = net0.get("slirpDns", {})
        if not net0.get("ok") or not net0.get("hostOnline"):
            raise RuntimeError(f"Expected hostOnline=true in net status: {net0}")
        if not vnet0.get("ok") or not vnet0.get("status_acked") or not vnet0.get("link_up"):
            raise RuntimeError(f"VirtIO-Net VIRTIO_NET_F_STATUS not active: {vnet0}")
        if not slirp0.get("ok") or not slirp0.get("active_dns_servers"):
            raise RuntimeError(f"Slirp active-route DNS not active: {slirp0}")
        results["initial_host_dns"] = net0.get("hostDnsServers", [])
        results["initial_slirp_dns"] = slirp0.get("active_dns_servers", [])
        results["virtio_net_status_acked"] = bool(vnet0.get("status_acked"))

        # Ensure guest proxy starts OFF so DNS & carrier tests go directly over VirtIO-Net + slirp
        px_init_off = run_ctl(ctl_exe, daemon_pipe, ["net", "set-proxy", "off"], timeout=20.0)
        if not px_init_off.get("ok"):
            raise RuntimeError(f"Initial set-proxy off failed: {px_init_off}")

        # Install WsaDexProbe (0 ADB)
        inst = run_ctl(
            ctl_exe, daemon_pipe, ["install", str(dex_apk), "org.wsa.probe.dex"], timeout=90.0
        )
        if not inst.get("ok"):
            raise RuntimeError(f"install WsaDexProbe failed: {inst}")
        print("[F5] Installed WsaDexProbe (0 ADB)", flush=True)

        # 3. Dynamic Active-Route DNS Hot-Switch: Route A -> Route B -> Auto
        set_dns_a = run_ctl(
            ctl_exe, daemon_pipe, ["net", "set-dns", f"127.0.0.1:{dns_a.port}"], timeout=15.0
        )
        print(f"[F5] set-dns Route A: {set_dns_a}", flush=True)
        if not set_dns_a.get("ok") or not set_dns_a.get("override"):
            raise RuntimeError(f"set-dns Route A failed: {set_dns_a}")

        url_a = f"http://f5-route-a.wsa.local:{http_srv.port}/dns-a"
        hit_a = run_guest_url_probe(
            ctl_exe,
            daemon_pipe,
            url_a,
            wait_fn=lambda: dns_a.query_count("f5-route-a.wsa.local") > 0 and http_srv.hit_count("/dns-a") > 0,
            wait_sec=10.0,
        )
        print(
            f"[F5] Route A result: hit={hit_a} dnsA_queries={dns_a.queries} http_a={http_srv.hit_count('/dns-a')}",
            flush=True,
        )
        if not hit_a:
            raise RuntimeError(
                f"DNS Route A probe failed: dnsA={dns_a.queries}, http_a={http_srv.hit_count('/dns-a')}"
            )

        # Hot-switch active DNS to Route B + pulse VirtIO-Net carrier link (simulates Wi-Fi -> Ethernet)
        set_dns_b = run_ctl(
            ctl_exe, daemon_pipe, ["net", "set-dns", f"127.0.0.1:{dns_b.port}"], timeout=15.0
        )
        pulse_resp = run_ctl(
            ctl_exe, daemon_pipe, ["net", "pulse", "--down-ms", "250"], timeout=15.0
        )
        print(f"[F5] set-dns Route B: {set_dns_b} | pulse: {pulse_resp}", flush=True)
        if not set_dns_b.get("ok") or not pulse_resp.get("ok") or not pulse_resp.get("notified"):
            raise RuntimeError(f"DNS Route B switch or carrier pulse failed: {set_dns_b} / {pulse_resp}")
        time.sleep(3.5)

        url_b = f"http://f5-route-b.wsa.local:{http_srv.port}/dns-b"
        hit_b = run_guest_url_probe(
            ctl_exe,
            daemon_pipe,
            url_b,
            wait_fn=lambda: dns_b.query_count("f5-route-b.wsa.local") > 0 and http_srv.hit_count("/dns-b") > 0,
            wait_sec=10.0,
        )
        print(
            f"[F5] Route B result: hit={hit_b} dnsB_queries={dns_b.queries} http_b={http_srv.hit_count('/dns-b')}",
            flush=True,
        )
        if not hit_b:
            raise RuntimeError(
                f"DNS Route B hot-switch failed: dnsB={dns_b.queries}, http_b={http_srv.hit_count('/dns-b')}"
            )

        # Restore automatic host active-route DNS
        dns_auto = run_ctl(ctl_exe, daemon_pipe, ["net", "set-dns", "auto"], timeout=15.0)
        print(f"[F5] set-dns auto: {dns_auto}", flush=True)
        if not dns_auto.get("ok") or dns_auto.get("override") or not dns_auto.get("active_dns_servers"):
            raise RuntimeError(f"set-dns auto failed: {dns_auto}")

        results["dns_route_a_queries"] = dns_a.query_count("f5-route-a.wsa.local")
        results["dns_route_a_http_hits"] = http_srv.hit_count("/dns-a")
        results["dns_route_b_queries"] = dns_b.query_count("f5-route-b.wsa.local")
        results["dns_route_b_http_hits"] = http_srv.hit_count("/dns-b")
        results["dns_hot_switch_pass"] = True

        # 4. VirtIO-Net Carrier Link Down (Host Offline) -> Link Up (Host Online Recovery)
        link_down = run_ctl(ctl_exe, daemon_pipe, ["net", "set-link", "down"], timeout=15.0)
        print(f"[F5] set-link down: {link_down}", flush=True)
        if not link_down.get("ok") or link_down.get("link_up") is not False or not link_down.get("notified"):
            raise RuntimeError(f"set-link down failed: {link_down}")
        time.sleep(2.0)

        run_guest_url_probe(
            ctl_exe,
            daemon_pipe,
            f"http://{lan_ip}:{http_srv.port}/offline",
            wait_fn=lambda: http_srv.hit_count("/offline") > 0,
            wait_sec=3.0,
        )
        offline_hits = http_srv.hit_count("/offline")
        print(f"[F5] Offline HTTP hits (expect 0): {offline_hits}", flush=True)
        if offline_hits != 0:
            raise RuntimeError(f"Traffic leaked while VirtIO-Net carrier link was down: hits={offline_hits}")

        link_up = run_ctl(ctl_exe, daemon_pipe, ["net", "set-link", "up"], timeout=15.0)
        print(f"[F5] set-link up: {link_up}", flush=True)
        if not link_up.get("ok") or link_up.get("link_up") is not True or not link_up.get("notified"):
            raise RuntimeError(f"set-link up failed: {link_up}")
        time.sleep(3.5)

        online_hit = run_guest_url_probe(
            ctl_exe,
            daemon_pipe,
            f"http://{lan_ip}:{http_srv.port}/online",
            wait_fn=lambda: http_srv.hit_count("/online") > 0,
            wait_sec=10.0,
        )
        online_hits = http_srv.hit_count("/online")
        print(f"[F5] Online recovery HTTP hits (expect >=1): {online_hits}", flush=True)
        if not online_hit or online_hits < 1:
            raise RuntimeError(f"Guest failed to recover after VirtIO-Net link up: hits={online_hits}")

        results["carrier_offline_hits"] = offline_hits
        results["carrier_online_recovery_hits"] = online_hits
        results["carrier_link_sync_pass"] = True

        # 5. Scoped Windows System Proxy Sync over AF_VSOCK 22357 (Zero Host Loopback Exposure)
        px_on = run_ctl(
            ctl_exe,
            daemon_pipe,
            ["net", "set-proxy", f"127.0.0.1:{proxy_srv.port}", "--exclusions", "localhost,127.0.0.1"],
            timeout=20.0,
        )
        print(f"[F5] set-proxy manual: {px_on}", flush=True)
        if (
            not px_on.get("ok")
            or not px_on.get("httpProxyEnabled")
            or int(px_on.get("tunnelPort", 0)) != 18080
        ):
            raise RuntimeError(f"set-proxy manual failed: {px_on}")
        time.sleep(1.5)

        # Unresolvable domain: ONLY succeeds if Android routes HTTP via 127.0.0.1:18080 -> AF_VSOCK 22357 -> proxy_srv!
        proxy_hit = run_guest_url_probe(
            ctl_exe,
            daemon_pipe,
            "http://proxy-probe.wsa.local/f5-check",
            wait_fn=lambda: proxy_srv.matching_count("proxy-probe.wsa.local/f5-check") > 0,
            wait_sec=10.0,
        )
        net_mid = run_ctl(ctl_exe, daemon_pipe, ["net", "status"], timeout=15.0)
        print(
            f"[F5] Scoped proxy result: hit={proxy_hit} requests={proxy_srv.requests} "
            f"tunnel_conns={net_mid.get('proxyTunnelConnections')}",
            flush=True,
        )
        if not proxy_hit or int(net_mid.get("proxyTunnelConnections", 0)) < 1:
            raise RuntimeError(
                f"Scoped proxy tunnel failed: requests={proxy_srv.requests} status={net_mid}"
            )

        # Turn proxy OFF cleanly and verify Settings.Global.HTTP_PROXY cleared
        px_off = run_ctl(ctl_exe, daemon_pipe, ["net", "set-proxy", "off"], timeout=20.0)
        print(f"[F5] set-proxy off: {px_off}", flush=True)
        if (
            not px_off.get("ok")
            or px_off.get("httpProxyEnabled") is not False
            or int(px_off.get("tunnelPort", -1)) != 0
            or px_off.get("appliedProxy", "x") != ""
        ):
            raise RuntimeError(f"set-proxy off did not clear guest proxy cleanly: {px_off}")
        time.sleep(1.0)

        # Security boundary audit: guest MUST NOT be able to reach unallowlisted host loopback port via 10.0.2.2
        run_guest_url_probe(
            ctl_exe,
            daemon_pipe,
            f"http://10.0.2.2:{canary_srv.port}/escape",
            wait_fn=lambda: canary_srv.count() > 0,
            wait_sec=3.0,
        )
        canary_hits = canary_srv.count()
        print(f"[F5] Unallowlisted host loopback canary hits (expect 0): {canary_hits}", flush=True)
        if canary_hits != 0:
            raise RuntimeError(
                f"SECURITY VIOLATION: guest reached unallowlisted host loopback port (hits={canary_hits})"
            )

        net_final = run_ctl(ctl_exe, daemon_pipe, ["net", "status"], timeout=15.0)
        results["proxy_tunnel_port"] = 18080
        results["proxy_requests_matched"] = proxy_srv.matching_count("proxy-probe.wsa.local/f5-check")
        results["proxy_tunnel_connections"] = int(net_final.get("proxyTunnelConnections", 0))
        results["slirp_dns_queries_intercepted"] = int(
            net_final.get("slirpDns", {}).get("dns_queries_intercepted", 0)
        )
        results["host_loopback_canary_hits"] = canary_hits
        results["scoped_proxy_sync_pass"] = True

        # 6. Graceful shutdown & clean process/SELinux audit
        sd = run_ctl(ctl_exe, daemon_pipe, ["shutdown"], timeout=20.0)
        if not sd.get("ok"):
            raise RuntimeError(f"shutdown RPC failed: {sd}")
        daemon_rc = daemon_proc.wait(timeout=60)
        results["daemon_exit_code"] = daemon_rc
        if daemon_rc != 0:
            raise RuntimeError(f"wsa-daemon exited non-zero: {daemon_rc}")

        time.sleep(1.0)
        procs = count_processes(["crosvm", "wsa-window-host", "wsa-daemon", "adb"])
        results["lingering_processes"] = procs
        if any(v > 0 for v in procs.values()):
            raise RuntimeError(f"Lingering processes after shutdown: {procs}")

        hvc_log = vm_log_dir / "kernel_hvc0.log"
        hvc_text = hvc_log.read_text(encoding="utf-8", errors="replace") if hvc_log.is_file() else ""
        avc_matches = re.findall(r"avc:\s+denied.*wsa_bridge[^\r\n]*", hvc_text)
        results["wsa_bridge_avc_denials"] = len(avc_matches)
        if avc_matches:
            raise RuntimeError(f"Found wsa_bridge SELinux AVC denials: {avc_matches[:5]}")

        summary_path = log_dir / "f5-summary.json"
        summary_path.write_text(json.dumps(results, indent=2), encoding="utf-8")
        print("\n=== WHP F5 ACCEPTANCE PASSED ===", flush=True)
        print(json.dumps(results, indent=2), flush=True)
        return 0
    finally:
        if daemon_proc.poll() is None:
            subprocess.run(
                ["taskkill.exe", "/PID", str(daemon_proc.pid), "/T", "/F"],
                check=False,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            try:
                daemon_proc.wait(timeout=10)
            except Exception:
                pass
        daemon_stdout.close()
        daemon_stderr.close()
        http_srv.close()
        dns_a.close()
        dns_b.close()
        proxy_srv.close()
        canary_srv.close()
        if not args.keep_work_disks:
            shutil.rmtree(work_disk_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
