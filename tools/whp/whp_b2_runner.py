#!/usr/bin/env python3
"""Windows Medium-Integrity WHP B2 acceptance runner (zero ADB)."""

from __future__ import annotations

import argparse
import base64
import ctypes
from ctypes import wintypes
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import threading
import time
import uuid

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
OPEN_EXISTING = 3
FILE_FLAG_OVERLAPPED = 0x40000000
INVALID_HANDLE_VALUE = wintypes.HANDLE(-1).value
ERROR_IO_PENDING = 997


class OVERLAPPED(ctypes.Structure):
    _fields_ = [
        ("Internal", ctypes.c_void_p),
        ("InternalHigh", ctypes.c_void_p),
        ("Offset", wintypes.DWORD),
        ("OffsetHigh", wintypes.DWORD),
        ("hEvent", wintypes.HANDLE),
    ]


kernel32.CreateFileW.argtypes = [
    wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
    wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
]
kernel32.CreateFileW.restype = wintypes.HANDLE
kernel32.CreateEventW.argtypes = [ctypes.c_void_p, wintypes.BOOL, wintypes.BOOL, wintypes.LPCWSTR]
kernel32.CreateEventW.restype = wintypes.HANDLE
kernel32.ResetEvent.argtypes = [wintypes.HANDLE]
kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
kernel32.WaitForSingleObject.restype = wintypes.DWORD
kernel32.ReadFile.argtypes = [
    wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(OVERLAPPED),
]
kernel32.ReadFile.restype = wintypes.BOOL
kernel32.WriteFile.argtypes = [
    wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(OVERLAPPED),
]
kernel32.WriteFile.restype = wintypes.BOOL
kernel32.GetOverlappedResult.argtypes = [
    wintypes.HANDLE, ctypes.POINTER(OVERLAPPED), ctypes.POINTER(wintypes.DWORD), wintypes.BOOL,
]
kernel32.GetOverlappedResult.restype = wintypes.BOOL
kernel32.CancelIoEx.argtypes = [wintypes.HANDLE, ctypes.POINTER(OVERLAPPED)]
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]


class DuplexConsolePipe:
    """Overlapped Named Pipe client connecting to crosvm's type=namedpipe serial server."""

    def __init__(self, path: str):
        self.path = path
        self.h = INVALID_HANDLE_VALUE
        self.rd_evt = kernel32.CreateEventW(None, True, False, None)
        self.wr_evt = kernel32.CreateEventW(None, True, False, None)
        self.connected = False

    def ensure_connected(self, timeout_ms: int = 100) -> bool:
        if self.connected and self.h != INVALID_HANDLE_VALUE:
            return True
        deadline = time.time() + max(timeout_ms / 1000.0, 0.01)
        while True:
            h = kernel32.CreateFileW(
                self.path,
                GENERIC_READ | GENERIC_WRITE,
                0,
                None,
                OPEN_EXISTING,
                FILE_FLAG_OVERLAPPED,
                None,
            )
            if h != INVALID_HANDLE_VALUE:
                self.h = h
                self.connected = True
                return True
            if time.time() >= deadline:
                return False
            time.sleep(0.05)

    def read_some(self, max_bytes: int = 4096) -> bytes:
        if not self.ensure_connected(100):
            return b""
        buf = ctypes.create_string_buffer(max_bytes)
        n = wintypes.DWORD(0)
        ov = OVERLAPPED()
        ov.hEvent = self.rd_evt
        kernel32.ResetEvent(self.rd_evt)
        ok = kernel32.ReadFile(self.h, buf, max_bytes, ctypes.byref(n), ctypes.byref(ov))
        if ok:
            return buf.raw[: n.value]
        err = ctypes.get_last_error()
        if err == ERROR_IO_PENDING:
            if kernel32.WaitForSingleObject(self.rd_evt, 100) == 0:
                if kernel32.GetOverlappedResult(self.h, ctypes.byref(ov), ctypes.byref(n), False):
                    return buf.raw[: n.value]
            else:
                kernel32.CancelIoEx(self.h, ctypes.byref(ov))
                kernel32.GetOverlappedResult(self.h, ctypes.byref(ov), ctypes.byref(n), True)
                if n.value > 0:
                    return buf.raw[: n.value]
        return b""

    def write_all(self, data: bytes) -> bool:
        if not self.ensure_connected(5000):
            return False
        pos = 0
        while pos < len(data):
            chunk = data[pos : pos + 256]
            n = wintypes.DWORD(0)
            ov = OVERLAPPED()
            ov.hEvent = self.wr_evt
            kernel32.ResetEvent(self.wr_evt)
            ok = kernel32.WriteFile(self.h, chunk, len(chunk), ctypes.byref(n), ctypes.byref(ov))
            if not ok:
                err = ctypes.get_last_error()
                if err == ERROR_IO_PENDING:
                    if kernel32.WaitForSingleObject(self.wr_evt, 5000) != 0:
                        return False
                    if not kernel32.GetOverlappedResult(self.h, ctypes.byref(ov), ctypes.byref(n), False):
                        return False
                else:
                    return False
            pos += n.value
            time.sleep(0.01)
        return True

    def close(self) -> None:
        if self.h != INVALID_HANDLE_VALUE:
            kernel32.CancelIoEx(self.h, None)
            kernel32.CloseHandle(self.h)
            self.h = INVALID_HANDLE_VALUE
        if self.rd_evt:
            kernel32.CloseHandle(self.rd_evt)
            self.rd_evt = None
        if self.wr_evt:
            kernel32.CloseHandle(self.wr_evt)
            self.wr_evt = None


def verify_sha256sums(image_dir: Path) -> None:
    sums_path = image_dir / "SHA256SUMS"
    if not sums_path.is_file():
        raise RuntimeError(f"Missing {sums_path}")
    for line in sums_path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        expected, rel = line.split(None, 1)
        rel = rel.strip()
        target = image_dir / rel
        if not target.is_file():
            raise RuntimeError(f"SHA256SUMS target missing: {target}")
        h = hashlib.sha256()
        with target.open("rb") as f:
            while True:
                chunk = f.read(4 * 1024 * 1024)
                if not chunk:
                    break
                h.update(chunk)
        actual = h.hexdigest()
        if actual != expected.lower():
            raise RuntimeError(f"SHA-256 mismatch for {rel}: expected {expected}, got {actual}")
        print(f"SHA256 OK  {rel} ({actual[:16]}...)", flush=True)


def get_lan_gateway_url() -> str:
    try:
        out = subprocess.check_output(
            [
                "powershell.exe", "-NoProfile", "-Command",
                "(Get-NetRoute -AddressFamily IPv4 -DestinationPrefix '0.0.0.0/0' | "
                "Where-Object { $_.NextHop -and $_.NextHop -ne '0.0.0.0' -and $_.InterfaceAlias -ne 'vEthernet (Default Switch)' } | "
                "Sort-Object RouteMetric | Select-Object -First 1).NextHop",
            ],
            text=True,
            timeout=10,
        ).strip()
        if out and out != "0.0.0.0":
            return f"http://{out}/"
    except Exception:
        pass
    return "http://192.168.50.1/"


def push_file_via_hvc1(session: "WhpGuestSession", local_path: Path, remote_path: str) -> None:
    """Transfer a small test APK into guest over hvc1 without ADB or host-loopback exposure."""
    raw = local_path.read_bytes()
    expected_sha = hashlib.sha256(raw).hexdigest()
    b64 = base64.b64encode(raw).decode("ascii")
    b64_path = remote_path + ".b64"
    session.run_sh(f"rm -f {remote_path} {b64_path}", timeout=10.0)
    # Write in small lines so tty line discipline never overflows
    chunk_size = 512
    for off in range(0, len(b64), chunk_size):
        chunk = b64[off : off + chunk_size]
        op = ">" if off == 0 else ">>"
        session.run_sh(f"printf '%s' '{chunk}' {op} {b64_path}", timeout=15.0)
    out = session.run_sh(
        f"base64 -d {b64_path} > {remote_path} && rm -f {b64_path} && sha256sum {remote_path}",
        timeout=20.0,
    )
    if expected_sha not in out:
        raise RuntimeError(f"SHA-256 mismatch transferring {local_path.name}: expected {expected_sha}, got {out}")


def is_image_os_readonly(image_dir: Path) -> bool:
    manifest_file = image_dir / "manifest.txt"
    if not manifest_file.is_file():
        return False
    for ln in manifest_file.read_text(encoding="utf-8", errors="replace").splitlines():
        if ln.strip() == "os_readonly=1":
            return True
    return False


class WhpGuestSession:
    def __init__(
        self,
        runtime_dir: Path,
        image_dir: Path,
        run_log_dir: Path,
        label: str,
        disk_dir: Path | None = None,
        enable_zerocopy: bool = False,
        cpus: int = 4,
        mem_mb: int = 4096,
        no_console: bool = False,
    ):
        self.runtime_dir = runtime_dir
        self.image_dir = image_dir
        self.disk_dir = disk_dir or image_dir
        self.run_log_dir = run_log_dir
        self.label = label
        self.enable_zerocopy = enable_zerocopy
        self.cpus = cpus
        self.mem_mb = mem_mb
        self.no_console = no_console
        self.run_log_dir.mkdir(parents=True, exist_ok=True)
        self.host_guid = str(uuid.uuid4())
        self.pipe_console = rf"\\.\pipe\WsaWhpB2Console_{uuid.uuid4().hex[:8]}"
        self.console: DuplexConsolePipe | None = None
        self.proc: subprocess.Popen | None = None
        self.stop_flag = False
        self.buf_lock = threading.Lock()
        self.captured = bytearray()
        self._reader_thread: threading.Thread | None = None
        self._stdout_f = None
        self._stderr_f = None

    def start(self) -> None:
        self.console = None if self.no_console else DuplexConsolePipe(self.pipe_console)
        cmdline_tokens = (self.image_dir / "kernel-cmdline.txt").read_text(encoding="utf-8").split()

        args = [
            str(self.runtime_dir / "crosvm.exe"),
            "run-mp",
            "--hypervisor", "whpx",
            "--cpus", str(self.cpus),
            "--mem", str(self.mem_mb),
            "--initrd", str(self.image_dir / "initrd.img"),
        ]
        for tok in cmdline_tokens:
            args.extend(["--params", tok])
        primary_display = (
            "displays=[[mode=windowed[256,256],hidden=true,dpi=[160,160],refresh-rate=60]]"
            if self.enable_zerocopy
            else "displays=[[mode=windowed[720,1280],hidden=true,dpi=[320,320],refresh-rate=60]]"
        )
        if is_image_os_readonly(self.image_dir) or not (self.disk_dir / "os.img").is_file():
            os_block_arg = f"path={self.image_dir / 'os.img'},ro=true,sparse=false,pci-address=00:01.0"
        else:
            os_block_arg = f"path={self.disk_dir / 'os.img'},pci-address=00:01.0"
        args.extend([
            "--block", os_block_arg,
            "--block", f"path={self.disk_dir / 'userdata.img'},pci-address=00:02.0",
            "--host-guid", self.host_guid,
            "--vsock", "cid=3",
            "--gpu",
            "backend=gfxstream,context-types=gfxstream-vulkan:gfxstream-composer,"
            "egl=false,gles=false,glx=false,surfaceless=false,vulkan=true,wsi=vk,"
            + primary_display,
            "--serial", f"hardware=serial,num=1,type=file,path={self.run_log_dir / 'earlycon.log'},earlycon=true",
            "--serial", f"hardware=virtio-console,num=1,type=file,path={self.run_log_dir / 'kernel_hvc0.log'},console=true",
        ])
        if not self.no_console:
            args.extend([
                "--serial", f"hardware=virtio-console,num=2,type=namedpipe,path={self.pipe_console}",
            ])
        args.extend([
            "--logs-directory", str(self.run_log_dir),
            str(self.image_dir / "kernel"),
        ])

        env = os.environ.copy()
        env["WSA_VSOCK_HOST_PORTS"] = "22355"
        if self.enable_zerocopy:
            env["WSA_DISPLAY_CTRL_PIPE"] = rf"\\.\pipe\{self.host_guid}\wsa-display-ctrl"
            env["WSA_ZEROCOPY_PIPE"] = rf"\\.\pipe\{self.host_guid}\wsa-zerocopy"
        self._stdout_f = open(self.run_log_dir / "crosvm.stdout.log", "wb")
        self._stderr_f = open(self.run_log_dir / "crosvm.stderr.log", "wb")
        self.proc = subprocess.Popen(
            args,
            cwd=str(self.runtime_dir),
            env=env,
            stdout=self._stdout_f,
            stderr=self._stderr_f,
        )
        print(f"[{self.label}] Launched crosvm PID={self.proc.pid} host_guid={self.host_guid} zerocopy={self.enable_zerocopy}", flush=True)

        if not self.no_console:
            def reader():
                with open(self.run_log_dir / "console_hvc1.log", "wb") as lf:
                    while not self.stop_flag:
                        if not self.console:
                            break
                        chunk = self.console.read_some(4096)
                        if not chunk:
                            time.sleep(0.05)
                            continue
                        lf.write(chunk)
                        lf.flush()
                        with self.buf_lock:
                            self.captured.extend(chunk)

            self._reader_thread = threading.Thread(target=reader, daemon=True)
            self._reader_thread.start()

    def run_sh(self, cmd: str, timeout: float = 30.0) -> str:
        assert self.console is not None
        tag = f"M_{uuid.uuid4().hex[:8]}"
        start_mark = f"__S_{tag}__"
        end_mark = f"__E_{tag}__"
        with self.buf_lock:
            offset = len(self.captured)
        # Split the marker tokens with shell quotes so PTY echo never matches start_mark/end_mark.
        full = f"echo '__S_'{tag}'__'; {cmd}; echo '__E_'{tag}'__'\n"
        if not self.console.write_all(full.encode("utf-8")):
            raise RuntimeError(f"Failed writing command to hvc1: {cmd}")
        deadline = time.time() + timeout
        start_b = start_mark.encode()
        end_b = end_mark.encode()
        while time.time() < deadline:
            with self.buf_lock:
                slice_b = bytes(self.captured[offset:])
            idx_s = slice_b.find(start_b)
            if idx_s >= 0:
                after_s = idx_s + len(start_b)
                if after_s < len(slice_b) and slice_b[after_s : after_s + 2] == b"\r\n":
                    after_s += 2
                elif after_s < len(slice_b) and slice_b[after_s : after_s + 1] == b"\n":
                    after_s += 1
                idx_e = slice_b.find(end_b, after_s)
                if idx_e >= 0:
                    body = slice_b[after_s:idx_e]
                    return body.decode("utf-8", "replace").replace("\r\n", "\n").strip()
            time.sleep(0.1)
        raise TimeoutError(f"Console command timed out after {timeout}s: {cmd}")

    def wait_for_boot(self, timeout: float = 300.0) -> float:
        t0 = time.time()
        deadline = t0 + timeout
        # Wait until console accepts input
        while time.time() < deadline:
            if self.proc and self.proc.poll() is not None:
                raise RuntimeError(f"crosvm exited prematurely during boot with rc={self.proc.returncode}")
            try:
                out = self.run_sh("getprop sys.boot_completed", timeout=5.0)
                if out.strip().splitlines()[-1:] == ["1"]:
                    return time.time() - t0
            except Exception:
                pass
            time.sleep(2.0)
        raise TimeoutError(f"Guest did not reach sys.boot_completed=1 within {timeout}s")

    def clean_shutdown(self, timeout: float = 45.0) -> int:
        def kill_process_tree(pid: int) -> None:
            subprocess.run(
                ["taskkill.exe", "/PID", str(pid), "/T", "/F"],
                check=False,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )

        if self.proc and self.proc.poll() is None:
            if not self.no_console:
                try:
                    if self.console and self.console.connected:
                        self.console.write_all(b"su 0 sync; su 0 setprop sys.powerctl shutdown\n")
                except Exception:
                    pass
                try:
                    rc = self.proc.wait(timeout=timeout)
                except subprocess.TimeoutExpired:
                    kill_process_tree(self.proc.pid)
                    try:
                        rc = self.proc.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        self.proc.kill()
                        rc = self.proc.wait(timeout=5)
            else:
                # Release user build has no debug console; let ext4 commit flush briefly, then terminate full run-mp tree.
                time.sleep(2.0)
                kill_process_tree(self.proc.pid)
                try:
                    rc = self.proc.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    self.proc.kill()
                    rc = self.proc.wait(timeout=5)
        else:
            rc = self.proc.returncode if self.proc else -1
            if self.proc:
                kill_process_tree(self.proc.pid)
        self.stop_flag = True
        if self.console:
            self.console.close()
        if self._reader_thread:
            self._reader_thread.join(timeout=2.0)
        if self._stdout_f:
            self._stdout_f.close()
        if self._stderr_f:
            self._stderr_f.close()
        # Wait briefly for Windows block-worker handles on os.img / userdata.img to release.
        for disk_name in ("userdata.img", "os.img"):
            disk_file = self.disk_dir / disk_name
            if disk_file.is_file():
                for _ in range(40):
                    try:
                        with disk_file.open("r+b"):
                            break
                    except OSError:
                        time.sleep(0.15)
        return rc


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-dir", required=True)
    parser.add_argument("--image-dir", required=True)
    parser.add_argument("--log-dir", required=True)
    parser.add_argument("--network-url", default="")
    parser.add_argument("--skip-sha-verify", action="store_true")
    parser.add_argument("--keep-work-disks", action="store_true")
    args = parser.parse_args()

    runtime_dir = Path(args.runtime_dir).resolve()
    image_dir = Path(args.image_dir).resolve()
    log_dir = Path(args.log_dir).resolve()
    log_dir.mkdir(parents=True, exist_ok=True)

    # Verify Medium Integrity
    groups_out = subprocess.check_output(["whoami.exe", "/groups"], text=True)
    has_medium = "S-1-16-8192" in groups_out
    admin_deny = ("S-1-5-32-544" not in groups_out) or ("deny only" in groups_out.lower() and "S-1-5-32-544" in groups_out)
    if not (has_medium and admin_deny):
        raise SystemExit(f"B2 runner MUST execute at Medium Integrity (non-admin)!\n{groups_out}")
    print("TOKEN OK  Medium Integrity (S-1-16-8192, Administrators=deny-only)", flush=True)

    if not args.skip_sha_verify:
        verify_sha256sums(image_dir)

    # Work on sparse userdata copy; when os_readonly=1, os.img stays 100% read-only in image_dir!
    work_disk_dir = log_dir / "work-disks"
    work_disk_dir.mkdir(parents=True, exist_ok=True)
    disks_to_copy = ("userdata.img",) if is_image_os_readonly(image_dir) else ("os.img", "userdata.img")
    for disk_name in disks_to_copy:
        src_disk = image_dir / disk_name
        dst_disk = work_disk_dir / disk_name
        if dst_disk.exists():
            dst_disk.unlink()
        dst_disk.write_bytes(b"")
        subprocess.run(["fsutil.exe", "sparse", "setflag", str(dst_disk)], check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        size = src_disk.stat().st_size
        chunk_sz = 1024 * 1024
        zero_chunk = b"\x00" * chunk_sz
        with src_disk.open("rb") as fin, dst_disk.open("r+b") as fout:
            fout.truncate(size)
            off = 0
            while True:
                buf = fin.read(chunk_sz)
                if not buf:
                    break
                if buf != (zero_chunk if len(buf) == chunk_sz else b"\x00" * len(buf)):
                    fout.seek(off)
                    fout.write(buf)
                off += len(buf)
    print(f"Prepared immutable sparse work disks in {work_disk_dir}", flush=True)

    network_url = args.network_url.strip() or get_lan_gateway_url()
    print(f"Network probe URL: {network_url}", flush=True)

    apk_dir = image_dir / "apks"
    if not apk_dir.is_dir():
        raise SystemExit(f"Missing probe APKs directory: {apk_dir}")
    apk_names = ("WsaDexProbe.apk", "WsaNativeProbe.apk", "WsaWebViewProbe.apk")

    results: dict[str, str] = {}
    boot1 = WhpGuestSession(runtime_dir, image_dir, log_dir / "boot1", "BOOT1", disk_dir=work_disk_dir)
    try:
        boot1.start()
        cold_sec = boot1.wait_for_boot(timeout=360.0)
        results["cold_boot_sec"] = f"{cold_sec:.1f}"
        print(f"[BOOT1] sys.boot_completed=1 in {cold_sec:.1f}s", flush=True)

        # Wait a few seconds for EthernetService DHCP + SurfaceFlinger stabilization
        time.sleep(5.0)
        boot1.run_sh("stty -echo 2>/dev/null || true", timeout=5.0)
        # Export Android ART classpath env vars into console shell so app_process/uiautomator works without ADB.
        bcp_out = boot1.run_sh(
            "eval \"$(su 0 sh -c 'tr \"\\0\" \"\\n\" < /proc/$(pidof zygote64)/environ' | grep -E '^(BOOTCLASSPATH|DEX2OATBOOTCLASSPATH|SYSTEMSERVERCLASSPATH|ANDROID_)=' | sed 's/^/export /')\"; echo BCP=${#BOOTCLASSPATH}",
            timeout=10.0,
        )
        print(f"[BOOT1] console env: {bcp_out}", flush=True)

        def last_line(out: str) -> str:
            lines = [ln.strip() for ln in out.splitlines() if ln.strip()]
            return lines[-1] if lines else ""

        enforce = last_line(boot1.run_sh("getenforce"))
        product = last_line(boot1.run_sh("getprop ro.product.name"))
        hardware = last_line(boot1.run_sh("getprop ro.hardware"))
        platform = last_line(boot1.run_sh("su 0 getprop ro.vendor.wsa.platform"))
        fp = last_line(boot1.run_sh("getprop ro.build.fingerprint"))
        results["selinux_boot1"] = enforce
        results["product"] = product
        results["hardware"] = hardware
        results["platform"] = platform
        results["fingerprint"] = fp
        print(f"[BOOT1] getenforce={enforce} product={product} hardware={hardware} platform={platform} fp={fp}", flush=True)
        if enforce != "Enforcing":
            raise RuntimeError(f"Expected Enforcing, got {enforce}")
        if product != "aosp_whp_x86_64" or hardware != "wsa_whp" or platform != "whp":
            raise RuntimeError(f"Unexpected product/hardware/platform: {product}/{hardware}/{platform}")

        # Wait for automatic eth0 DHCP + Android ConnectivityService active ETHERNET network
        eth0_ip = ""
        for _ in range(30):
            ip_out = boot1.run_sh("ip -4 addr show dev eth0")
            m = re.search(r"inet\s+(10\.0\.2\.\d+/\d+)", ip_out)
            if m:
                eth0_ip = m.group(1)
                break
            time.sleep(1.0)
        results["eth0_dhcp_ip"] = eth0_ip or "MISSING"
        print(f"[BOOT1] automatic eth0 DHCP: {eth0_ip}", flush=True)
        if not eth0_ip:
            raise RuntimeError("eth0 did not obtain automatic 10.0.2.x DHCP lease from libslirp")
        for _ in range(20):
            conn_out = boot1.run_sh("dumpsys connectivity | grep -iE 'ETHERNET.*CONNECTED|Active default network' | head -n 5", timeout=15.0)
            if "CONNECTED" in conn_out:
                print(f"[BOOT1] ConnectivityService:\n{conn_out}", flush=True)
                break
            time.sleep(1.0)

        # Verify SurfaceFlinger GPU hardware stack & zero SwiftShader
        sf_dump = boot1.run_sh("dumpsys SurfaceFlinger | grep -E 'GLES:|HWC|refresh-rate|Active mode' | head -n 20", timeout=20.0)
        sf_maps = boot1.run_sh("su 0 sh -c 'cat /proc/$(pidof surfaceflinger)/maps' | grep -iE 'vulkan|angle|egl|minigbm|swiftshader|pastel|llvmpipe' | awk '{print $6}' | sort -u", timeout=15.0)
        (log_dir / "boot1" / "surfaceflinger_gpu.txt").write_text(sf_dump + "\n--- MAPS ---\n" + sf_maps + "\n", encoding="utf-8")
        print(f"[BOOT1] SurfaceFlinger:\n{sf_dump}\n[BOOT1] SF GPU maps:\n{sf_maps}", flush=True)
        sf_has_hw = ("gfxstream" in sf_dump.lower()) and ("intel" in sf_dump.lower()) and ("angle" in sf_dump.lower())
        sf_has_ranchu = "vulkan.ranchu.so" in sf_maps and "libEGL_angle.so" in sf_maps and "minigbm" in sf_maps
        sf_no_sw = not any(bad in (sf_dump + sf_maps).lower() for bad in ("swiftshader", "llvmpipe", "vulkan.pastel", "libvk_swiftshader"))
        results["sf_hardware_gpu"] = str(sf_has_hw and sf_has_ranchu and sf_no_sw)
        if not (sf_has_hw and sf_has_ranchu and sf_no_sw):
            raise RuntimeError("SurfaceFlinger failed hardware GPU / zero-SwiftShader audit")

        # Install the 3 probe APKs via hvc1 base64 + pm install (zero ADB!)
        for apk_name in apk_names:
            remote_apk = f"/data/local/tmp/{apk_name}"
            push_file_via_hvc1(boot1, apk_dir / apk_name, remote_apk)
            inst_out = boot1.run_sh(
                f"pm install -r {remote_apk} && rm -f {remote_apk}",
                timeout=60.0,
            )
            print(f"[BOOT1] install {apk_name}: {inst_out}", flush=True)
            if "Success" not in inst_out:
                raise RuntimeError(f"Failed to install {apk_name}: {inst_out}")

        boot1.run_sh("wm dismiss-keyguard")

        def launch_and_dump_ui(pkg: str, act: str, extra: str, wait_markers: list[str], shot_name: str, timeout: float = 45.0, logcat_tag: str = "") -> str:
            boot1.run_sh(f"am force-stop {pkg}")
            if logcat_tag:
                boot1.run_sh("logcat -c", timeout=10.0)
            cmd = f"am start --display 0 -W -n {pkg}/{act}"
            if extra:
                cmd += f" {extra}"
            start_out = boot1.run_sh(cmd, timeout=30.0)
            if "Status: ok" not in start_out:
                raise RuntimeError(f"am start failed for {pkg}/{act}: {start_out}")
            deadline = time.time() + timeout
            last_ui = ""
            while time.time() < deadline:
                if logcat_tag:
                    top_act = boot1.run_sh("dumpsys activity activities | grep -E 'topResumedActivity|mResumedActivity' | head -n 4", timeout=15.0)
                    logs = boot1.run_sh(f"logcat -d -s {logcat_tag}:I", timeout=15.0)
                    last_ui = top_act + "\n" + logs
                else:
                    dump_err = boot1.run_sh("rm -f /data/local/tmp/b2-ui.xml && uiautomator dump /data/local/tmp/b2-ui.xml 2>&1 || true", timeout=20.0)
                    xml = boot1.run_sh("cat /data/local/tmp/b2-ui.xml 2>/dev/null || true", timeout=15.0)
                    last_ui = xml if xml.strip() else f"[uiautomator stderr]: {dump_err}"
                if all(m in last_ui for m in wait_markers):
                    boot1.run_sh(f"screencap -p /data/local/tmp/{shot_name}", timeout=15.0)
                    return last_ui
                time.sleep(1.5)
            crash_log = boot1.run_sh("logcat -d -b crash -t 25 2>/dev/null || true", timeout=15.0)
            raise RuntimeError(f"Timed out waiting for UI markers {wait_markers} in {pkg}; last UI:\n{last_ui[:1600]}\n[crash log]:\n{crash_log[:800]}")

        # 1) WsaDexProbe + LAN HTTP 200 + run=1 (animates every 33ms, verify resumed activity + WsaDexProbe logcat)
        dex_ui1 = launch_and_dump_ui(
            "org.wsa.probe.dex", ".MainActivity",
            f"--es network_url '{network_url}'",
            ["org.wsa.probe.dex/.MainActivity", "run=1", "featureAudit=PASS", "network-ok code=200"],
            "b2-dex-run1.png",
            logcat_tag="WsaDexProbe",
        )
        (log_dir / "boot1" / "dex_ui1.txt").write_text(dex_ui1 + "\n", encoding="utf-8")
        results["dex_run1_network_200"] = "PASS"
        print(f"[BOOT1] WsaDexProbe PASS (run=1, featureAudit=PASS, network-ok code=200)\n{dex_ui1}", flush=True)

        # 2) WsaNativeProbe (3 consecutive fresh launches to prove AHB race fix 3/3!)
        for attempt in range(1, 4):
            nat_ui = launch_and_dump_ui(
                "org.wsa.probe.nativeprobe", ".MainActivity", "",
                ["native-ok abi=x86_64", "vulkan-ok", "ahardwarebuffer=allocated", "gpu-submit=success", "egl-ok", "ANGLE", "Intel"],
                f"b2-native-{attempt}.png",
            )
            nat_maps = boot1.run_sh(
                "su 0 sh -c 'cat /proc/$(pidof org.wsa.probe.nativeprobe)/maps' | grep -iE 'vulkan|angle|egl|minigbm|swiftshader|pastel|llvmpipe' | awk '{print $6}' | sort -u",
                timeout=15.0,
            )
            if attempt == 3:
                (log_dir / "boot1" / "native_ui.xml").write_text(nat_ui, encoding="utf-8")
                (log_dir / "boot1" / "native_maps.txt").write_text(nat_maps, encoding="utf-8")
            if "vulkan.ranchu.so" not in nat_maps or any(bad in nat_maps.lower() for bad in ("swiftshader", "llvmpipe", "vulkan.pastel", "libvk_swiftshader")):
                raise RuntimeError(f"WsaNativeProbe attempt {attempt} bad GPU maps:\n{nat_maps}")
            print(f"[BOOT1] WsaNativeProbe attempt {attempt}/3 PASS (vulkan-ok + AHB + gpu-submit=success + ANGLE Intel, zero SwiftShader)", flush=True)
        results["native_vulkan_ahb_angle_3x"] = "PASS"

        # 3) WsaWebViewProbe (verify WebView DOM 'webview-ok' via uiautomator dump)
        wv_ui = launch_and_dump_ui(
            "org.wsa.probe.webview", ".MainActivity", "",
            ["webview-ok"],
            "b2-webview.png",
            timeout=60.0,
        )
        (log_dir / "boot1" / "webview_ui.xml").write_text(wv_ui, encoding="utf-8")
        results["webview_probe"] = "PASS"
        print("[BOOT1] WsaWebViewProbe PASS (webview-ok)", flush=True)

        # Clean shutdown #1
        rc1 = boot1.clean_shutdown(timeout=60.0)
        results["shutdown1_rc"] = str(rc1)
        print(f"[BOOT1] Clean shutdown rc={rc1}", flush=True)
        if rc1 != 0:
            raise RuntimeError(f"BOOT1 clean shutdown failed with rc={rc1}")
    except Exception:
        boot1.clean_shutdown(timeout=15.0)
        raise

    # Reboot #2 on the EXACT SAME os.img + userdata.img to prove encrypted userdata persistence (run=1 -> run=2)
    time.sleep(2.0)
    boot2 = WhpGuestSession(runtime_dir, image_dir, log_dir / "boot2", "BOOT2", disk_dir=work_disk_dir)
    try:
        boot2.start()
        warm_sec = boot2.wait_for_boot(timeout=180.0)
        results["warm_boot_sec"] = f"{warm_sec:.1f}"
        print(f"[BOOT2] Warm boot sys.boot_completed=1 in {warm_sec:.1f}s", flush=True)
        time.sleep(3.0)
        boot2.run_sh("stty -echo 2>/dev/null || true", timeout=5.0)

        enforce2 = last_line(boot2.run_sh("getenforce"))
        results["selinux_boot2"] = enforce2
        if enforce2 != "Enforcing":
            raise RuntimeError(f"BOOT2 expected Enforcing, got {enforce2}")

        boot2.run_sh("wm dismiss-keyguard")
        boot2.run_sh("logcat -c", timeout=10.0)
        boot2.run_sh("am force-stop org.wsa.probe.dex")
        boot2.run_sh(f"am start --display 0 -W -n org.wsa.probe.dex/.MainActivity --es network_url '{network_url}'", timeout=30.0)
        deadline = time.time() + 45.0
        dex_log2 = ""
        while time.time() < deadline:
            dex_log2 = boot2.run_sh("logcat -d -s WsaDexProbe:I", timeout=15.0)
            if "run=2" in dex_log2 and "network-ok code=200" in dex_log2:
                break
            time.sleep(1.5)
        (log_dir / "boot2" / "dex_ui2.txt").write_text(dex_log2 + "\n", encoding="utf-8")
        if "run=2" not in dex_log2 or "network-ok code=200" not in dex_log2:
            raise RuntimeError(f"BOOT2 persistence/network check failed; logcat:\n{dex_log2[:1600]}")
        results["dex_run2_persistence"] = "PASS"
        print(f"[BOOT2] WsaDexProbe persistence PASS (run=1 -> run=2, network-ok code=200)\n{dex_log2}", flush=True)

        rc2 = boot2.clean_shutdown(timeout=60.0)
        results["shutdown2_rc"] = str(rc2)
        print(f"[BOOT2] Clean shutdown rc={rc2}", flush=True)
        if rc2 != 0:
            raise RuntimeError(f"BOOT2 clean shutdown failed with rc={rc2}")
    except Exception:
        boot2.clean_shutdown(timeout=15.0)
        raise
    finally:
        if not args.keep_work_disks and work_disk_dir.exists():
            shutil.rmtree(work_disk_dir, ignore_errors=True)

    results["result"] = "PASS"
    summary_lines = [f"{k}={v}" for k, v in results.items()]
    summary_text = "\n".join(summary_lines) + "\n"
    (log_dir / "b2-summary.txt").write_text(summary_text, encoding="utf-8")
    print("\n=== WHP B2 SUMMARY ===\n" + summary_text, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
