#!/usr/bin/env python3
"""Windows Medium-Integrity WHP D1 release-user zero-ADB acceptance runner."""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from whp_b2_runner import WhpGuestSession, get_lan_gateway_url, is_image_os_readonly, verify_sha256sums  # noqa: E402
from whp_c1_runner import prepare_sparse_disks  # noqa: E402
from whp_c2_runner import parse_kv_line, verify_medium_integrity_and_no_adb  # noqa: E402


def detect_d1_marker(png_path: Path) -> str:
    """Classify top-third D1 visual marker (AMBER/GREEN/BLUE/PURPLE) using System.Drawing."""
    ps_code = (
        "Add-Type -AssemblyName System.Drawing; "
        f"$b = [Drawing.Bitmap]::FromFile('{str(png_path)}'); "
        "try { "
        "$amber=0;$green=0;$blue=0;$purple=0; "
        "$maxY=[Math]::Min([int]($b.Height/3), 420); "
        "for($y=0;$y -lt $maxY;$y+=2){ "
        "  for($x=16;$x -lt $b.Width-16;$x+=3){ "
        "    $p=$b.GetPixel($x,$y); $r=[int]$p.R; $g=[int]$p.G; $bl=[int]$p.B; "
        "    if($r -gt 130 -and $g -gt 70 -and $r -gt ($g*1.25) -and $bl -lt 110){$amber++} "
        "    if($g -gt 100 -and $g -gt ($r*1.35) -and $g -gt ($bl*1.25)){$green++} "
        "    if($bl -gt 120 -and $bl -gt ($g*1.35) -and $bl -gt ($r*1.4)){$blue++} "
        "    if($r -gt 60 -and $bl -gt 90 -and $bl -gt ($g*1.4) -and $r -gt ($g*1.4)){$purple++} "
        "  } "
        "} "
        "Write-Output \"COUNTS amber=$amber green=$green blue=$blue purple=$purple\"; "
        "if($amber -gt 500 -and $amber -gt ($green*1.5) -and $amber -gt ($blue*1.5) -and $amber -gt ($purple*1.5)){Write-Output 'AMBER'} "
        "elseif($green -gt 500 -and $green -gt ($amber*1.5) -and $green -gt ($blue*1.5) -and $green -gt ($purple*1.5)){Write-Output 'GREEN'} "
        "elseif($blue -gt 1000 -and $blue -gt ($amber*1.5) -and $blue -gt ($green*1.5) -and $blue -gt ($purple*1.5)){Write-Output 'BLUE'} "
        "elseif($purple -gt 500 -and $purple -gt ($amber*1.5) -and $purple -gt ($green*1.5) -and $purple -gt ($blue*1.5)){Write-Output 'PURPLE'} "
        "else{Write-Output 'UNKNOWN'} "
        "} finally { $b.Dispose() }"
    )
    out = subprocess.check_output(
        ["powershell.exe", "-NoProfile", "-Command", ps_code], text=True, timeout=30
    ).strip().splitlines()
    for ln in out:
        print(f"[D1 marker {png_path.name}] {ln}", flush=True)
    return out[-1].strip() if out else "UNKNOWN"


def replace_os_partitions_preserving_metadata(
    target_os_img: Path, fresh_os_img: Path, metadata_offset_bytes: int
) -> tuple[str, str]:
    """Copy ONLY partition 1..8 data bytes [1 MiB, metadata_offset_bytes), preserving GPT headers & metadata/misc/frp."""
    part1_offset_bytes = 2048 * 512  # Partition 1 starts at sector 2048 (1 MiB)
    if metadata_offset_bytes <= part1_offset_bytes:
        raise ValueError(f"Invalid metadata_offset_bytes: {metadata_offset_bytes}")
    tail_size = 64 * 1024 * 1024  # 64 MiB metadata partition

    def sha_tail(p: Path) -> str:
        h = hashlib.sha256()
        with p.open("rb") as f:
            f.seek(metadata_offset_bytes)
            rem = tail_size
            while rem > 0:
                chunk = f.read(min(1024 * 1024, rem))
                if not chunk:
                    break
                h.update(chunk)
                rem -= len(chunk)
        return h.hexdigest()

    meta_before = sha_tail(target_os_img)
    chunk_sz = 1024 * 1024
    with fresh_os_img.open("rb") as fin, target_os_img.open("r+b") as fout:
        off = part1_offset_bytes
        fin.seek(off)
        fout.seek(off)
        while off < metadata_offset_bytes:
            want = min(chunk_sz, metadata_offset_bytes - off)
            buf = fin.read(want)
            if not buf:
                break
            fout.write(buf)
            off += len(buf)
        fout.flush()
    meta_after = sha_tail(target_os_img)
    if meta_before != meta_after:
        raise RuntimeError(f"Metadata partition changed during OS replacement! {meta_before} != {meta_after}")
    return meta_before, meta_after


def verify_security_hello(stdout_text: str, label: str) -> None:
    checks = [
        (r"(?m)^bridge_build_type=user\r?$", "bridge_build_type=user"),
        (r"(?m)^bridge_build_tags=(dev|release)-keys\r?$", "bridge_build_tags=(dev|release)-keys"),
        (r"(?m)^bridge_secure=true\r?$", "bridge_secure=true"),
        (r"(?m)^bridge_debuggable=false\r?$", "bridge_debuggable=false"),
        (r"(?m)^bridge_selinux_enforced=true\r?$", "bridge_selinux_enforced=true"),
        (r"(?m)^bridge_adb_tcp_port=-1\r?$", "bridge_adb_tcp_port=-1"),
    ]
    for pat, desc in checks:
        if not re.search(pat, stdout_text):
            raise RuntimeError(f"D1 {label} failed security Hello check: missing {desc}")


def run_window_app(
    window_exe: Path,
    host_guid: str,
    name: str,
    apk_path: Path | None,
    package: str,
    activity: str,
    log_dir: Path,
    expected_marker: str = "",
    static_app: bool = False,
    skip_install: bool = False,
    network_url: str = "",
    screenshot_delay: int = 0,
    c3_mode: bool = False,
) -> dict[str, str]:
    shot1 = log_dir / f"d1-{name}.png"
    shot2 = log_dir / f"d1-{name}-w2.png"
    cmd = [
        str(window_exe),
        "--host-guid", host_guid,
        "--package", package,
        "--activity", activity,
        "--fps", "60",
        "--duration-seconds", "10",
        "--connect-wait-seconds", "240",
        "--screenshot", str(shot1),
    ]
    if skip_install:
        cmd.append("--skip-install")
    else:
        assert apk_path is not None
        cmd.extend(["--apk", str(apk_path)])
    if c3_mode:
        cmd.extend([
            "--second-activity", ".LockedActivity",
            "--width", "640", "--height", "960", "--density", "320",
            "--second-width", "640", "--second-height", "960", "--second-density", "320",
            "--second-fps", "60",
            "--c3-acceptance",
            "--second-screenshot", str(shot2),
        ])
    else:
        cmd.extend(["--width", "720", "--height", "1080", "--density", "320", "--acceptance"])
        if static_app:
            cmd.append("--static-app")
        if screenshot_delay > 0:
            cmd.extend(["--screenshot-delay-seconds", str(screenshot_delay)])
        if network_url:
            cmd.extend(["--network-url", network_url])

    print(f"[D1 {name}] Running: {' '.join(cmd)}", flush=True)
    proc = subprocess.run(
        cmd,
        cwd=str(window_exe.parent),
        capture_output=True,
        text=True,
        timeout=420,
    )
    (log_dir / f"d1-{name}.stdout.log").write_text(proc.stdout, encoding="utf-8")
    (log_dir / f"d1-{name}.stderr.log").write_text(proc.stderr, encoding="utf-8")
    print(proc.stdout, end="", flush=True)
    if proc.stderr:
        print(proc.stderr, end="", file=sys.stderr, flush=True)

    pass_marker = "[c3-acceptance] PASS" if c3_mode else "[acceptance] PASS"
    if proc.returncode != 0 or pass_marker not in proc.stdout:
        raise RuntimeError(f"D1 {name} failed (rc={proc.returncode})")
    verify_security_hello(proc.stdout, name)

    summary_prefix = "c3_acceptance_summary " if c3_mode else "acceptance_summary "
    kv: dict[str, str] = {}
    for ln in proc.stdout.splitlines():
        if ln.startswith(summary_prefix):
            kv.update(parse_kv_line(ln[len(summary_prefix):]))
    if kv.get("zero_copy_nt_handle") != "true" or kv.get("cpu_pixel_copy_bytes") != "0" or kv.get("mf_codec_loaded") != "false":
        raise RuntimeError(f"D1 {name} failed zero-copy/zero-codec check: {kv}")
    if kv.get("device_removed_hr") != "0x0":
        raise RuntimeError(f"D1 {name} TDR detected: {kv.get('device_removed_hr')}")

    if expected_marker:
        actual = detect_d1_marker(shot1)
        kv["marker"] = actual
        if actual != expected_marker:
            raise RuntimeError(f"D1 {name} expected visual marker {expected_marker}, got {actual} ({shot1})")
    return kv


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-dir", required=True)
    parser.add_argument("--image-dir", required=True)
    parser.add_argument("--replacement-image-dir", default="")
    parser.add_argument("--log-dir", required=True)
    parser.add_argument("--window-exe", required=True)
    parser.add_argument("--hostctl", required=True)
    parser.add_argument("--network-url", default="")
    parser.add_argument("--skip-sha-verify", action="store_true")
    parser.add_argument("--keep-work-disks", action="store_true")
    args = parser.parse_args()

    runtime_dir = Path(args.runtime_dir).resolve()
    image_dir = Path(args.image_dir).resolve()
    replacement_image_dir = Path(args.replacement_image_dir).resolve() if args.replacement_image_dir else image_dir
    log_dir = Path(args.log_dir).resolve()
    window_exe = Path(args.window_exe).resolve()
    hostctl = Path(args.hostctl).resolve()
    log_dir.mkdir(parents=True, exist_ok=True)

    verify_medium_integrity_and_no_adb()
    if not args.skip_sha_verify:
        verify_sha256sums(image_dir)

    # Audit packaged release manifest & absence of host adb.exe
    manifest = {}
    for ln in (image_dir / "manifest.txt").read_text(encoding="utf-8").splitlines():
        if "=" in ln:
            k, v = ln.split("=", 1)
            manifest[k.strip()] = v.strip()
    if manifest.get("build_type") != "user":
        raise SystemExit(f"D1 requires build_type=user, got {manifest.get('build_type')}")
    if (image_dir / "host-tools" / "adb.exe").exists():
        raise SystemExit("D1 release package unexpectedly contains host-tools/adb.exe!")
    os_readonly = manifest.get("os_readonly") == "1"
    meta_offset = int(manifest.get("metadata_offset_bytes", "0"))
    udata_meta_offset = int(manifest.get("userdata_metadata_offset_bytes", "0"))
    if not os_readonly and meta_offset <= 0:
        raise SystemExit(f"Missing valid metadata_offset_bytes in manifest.txt: {manifest}")
    if os_readonly and udata_meta_offset <= 0:
        raise SystemExit(f"Missing valid userdata_metadata_offset_bytes in os_readonly=1 manifest.txt: {manifest}")

    network_url = args.network_url.strip() or get_lan_gateway_url()
    apk_dir = image_dir / "apks"
    for name in ("WsaDexProbe.apk", "WsaNativeProbe.apk", "WsaWebViewProbe.apk"):
        if not (apk_dir / name).is_file():
            raise SystemExit(f"Missing D1 validation APK: {apk_dir / name}")

    results: dict[str, str] = {
        "token_integrity": "Medium(S-1-16-8192)",
        "build_type": "user",
        "fingerprint": manifest.get("fingerprint", ""),
        "network_url": network_url,
        "host_adb_in_package": "False",
    }

    def wait_bridge_and_dhcp(host_guid: str, label: str, settle_sec: float = 6.0) -> None:
        ping_proc = subprocess.run(
            [str(hostctl), "ping", "--host-guid", host_guid, "--wait-seconds", "240"],
            capture_output=True, text=True, timeout=260,
        )
        (log_dir / f"d1-{label}-ping.log").write_text(ping_proc.stdout + ping_proc.stderr, encoding="utf-8")
        if ping_proc.returncode != 0 or "ping ok" not in ping_proc.stdout:
            raise RuntimeError(f"D1 {label} bridge ping failed (rc={ping_proc.returncode}): {ping_proc.stderr}")
        print(f"[D1 {label}] WsaBridge ready; waiting {settle_sec:.0f}s for eth0 DHCP...", flush=True)
        time.sleep(settle_sec)

    # --- ISOLATED C1 (26/26) ON USER RELEASE BUILD (separate sparse disks so boot1 WsaDexProbe starts at run=1!) ---
    work_disk_c1 = log_dir / "work-disks-c1"
    prepare_sparse_disks(image_dir, work_disk_c1)
    boot_c1 = WhpGuestSession(
        runtime_dir, image_dir, log_dir / "boot-c1", "D1-C1",
        disk_dir=work_disk_c1, enable_zerocopy=False, cpus=4, mem_mb=4096, no_console=True,
    )
    try:
        boot_c1.start()
        c1_proc = subprocess.run(
            [
                str(hostctl), "c1-acceptance",
                "--host-guid", boot_c1.host_guid,
                "--apk", str(apk_dir / "WsaDexProbe.apk"),
                "--package", "org.wsa.probe.dex",
                "--wait-seconds", "240",
            ],
            capture_output=True, text=True, timeout=420,
        )
        (log_dir / "d1-c1.stdout.log").write_text(c1_proc.stdout, encoding="utf-8")
        (log_dir / "d1-c1.stderr.log").write_text(c1_proc.stderr, encoding="utf-8")
        print(c1_proc.stdout, end="", flush=True)
        if c1_proc.returncode != 0 or "checks_passed=26/26" not in c1_proc.stdout:
            raise RuntimeError(f"D1 C1 26/26 on user build failed (rc={c1_proc.returncode})")
        for sec_check in ("build_type=user", "secure=true", "debuggable=false", "selinux_enforced=true", "adb_tcp_port=-1"):
            if sec_check not in c1_proc.stdout:
                raise RuntimeError(f"D1 C1 security audit missing {sec_check}")
        results["d1_c1_checks"] = "26/26"
    finally:
        boot_c1.clean_shutdown(timeout=15.0)
        if not args.keep_work_disks and work_disk_c1.exists():
            shutil.rmtree(work_disk_c1, ignore_errors=True)

    # --- BOOT 1: Dex(AMBER run=1) + Native(BLUE) + WebView(PURPLE) ---
    work_disk_dir = log_dir / "work-disks"
    prepare_sparse_disks(image_dir, work_disk_dir)
    try:
        boot1 = WhpGuestSession(
            runtime_dir, image_dir, log_dir / "boot1", "D1-BOOT1",
            disk_dir=work_disk_dir, enable_zerocopy=True, cpus=4, mem_mb=4096, no_console=True,
        )
        try:
            boot1.start()
            wait_bridge_and_dhcp(boot1.host_guid, "boot1", settle_sec=6.0)

            # 1) WsaDexProbe (install fresh -> run=1, LAN HTTP 200 -> AMBER marker)
            dex1 = run_window_app(
                window_exe, boot1.host_guid, "dex-before",
                apk_dir / "WsaDexProbe.apk", "org.wsa.probe.dex", ".MainActivity",
                log_dir, expected_marker="AMBER", network_url=network_url, screenshot_delay=8,
            )
            results["dex_before_marker"] = dex1["marker"]
            results["dex_before_fps"] = dex1.get("presented_fps", "")

            # 2) WsaNativeProbe (GPU Vulkan/AHB/ANGLE -> BLUE marker)
            nat = run_window_app(
                window_exe, boot1.host_guid, "native",
                apk_dir / "WsaNativeProbe.apk", "org.wsa.probe.nativeprobe", ".MainActivity",
                log_dir, expected_marker="BLUE", static_app=True, screenshot_delay=4,
            )
            results["native_marker"] = nat["marker"]

            # 3) WsaWebViewProbe (Chromium WebView DOM + 9s delayed PURPLE marker)
            wv = run_window_app(
                window_exe, boot1.host_guid, "webview",
                apk_dir / "WsaWebViewProbe.apk", "org.wsa.probe.webview", ".MainActivity",
                log_dir, expected_marker="PURPLE", static_app=True, screenshot_delay=15,
            )
            results["webview_marker"] = wv["marker"]

            boot1.clean_shutdown(timeout=15.0)
        except Exception:
            boot1.clean_shutdown(timeout=15.0)
            raise

        # --- OS-only image upgrade (100% read-only os.img switched directly to replacement_image_dir while
        #     preserving userdata.img [userdata + metadata/misc/frp], or legacy partition 1..8 splice) ---
        time.sleep(2.0)
        if replacement_image_dir != image_dir and not args.skip_sha_verify:
            verify_sha256sums(replacement_image_dir)
        if (replacement_image_dir / "host-tools" / "adb.exe").exists():
            raise RuntimeError("Replacement release package unexpectedly contains host-tools/adb.exe!")

        boot2_image_dir = image_dir
        if os_readonly:
            verify_sha256sums(image_dir)  # Proves boot1 read-only os.img in image_dir was not modified by 1 bit!
            boot2_image_dir = replacement_image_dir
            results["os_readonly_mounted"] = "True"
            results["replacement_image_dir"] = str(replacement_image_dir)
            print(
                f"[D1] Read-only os.img verified byte-identical after Boot 1; switching Boot 2 directly to "
                f"read-only {replacement_image_dir / 'os.img'} while preserving userdata.img!",
                flush=True,
            )
        else:
            meta_before, meta_after = replace_os_partitions_preserving_metadata(
                work_disk_dir / "os.img", replacement_image_dir / "os.img", meta_offset
            )
            results["replacement_image_dir"] = str(replacement_image_dir)
            results["metadata_sha256_preserved"] = f"{meta_before[:16]}=={meta_after[:16]}"
            print(
                f"[D1] OS-only partition replacement OK from {replacement_image_dir.name}; "
                f"metadata SHA-256 preserved ({meta_before[:16]}...)",
                flush=True,
            )

        # --- BOOT 2: Dex(--skip-install -> GREEN run=2 persisted!) + C3 dual-window on user build! ---
        boot2 = WhpGuestSession(
            runtime_dir, boot2_image_dir, log_dir / "boot2", "D1-BOOT2",
            disk_dir=work_disk_dir, enable_zerocopy=True, cpus=4, mem_mb=4096, no_console=True,
        )
        try:
            boot2.start()
            wait_bridge_and_dhcp(boot2.host_guid, "boot2", settle_sec=5.0)

            dex2 = run_window_app(
                window_exe, boot2.host_guid, "dex-after",
                None, "org.wsa.probe.dex", ".MainActivity",
                log_dir, expected_marker="GREEN", skip_install=True, network_url=network_url, screenshot_delay=8,
            )
            results["dex_after_marker"] = dex2["marker"]
            results["userdata_persistence_after_os_replace"] = "PASS"

            c3 = run_window_app(
                window_exe, boot2.host_guid, "c3-release",
                None, "org.wsa.probe.dex", ".MainActivity",
                log_dir, skip_install=True, c3_mode=True,
            )
            results["d1_c3_w1_fps"] = c3.get("w1_fps", "")
            results["d1_c3_w2_fps"] = c3.get("w2_fps", "")
            results["d1_c3_w1_p95_ms"] = c3.get("w1_p95_ms", "")
            results["d1_c3_w2_p95_ms"] = c3.get("w2_p95_ms", "")
            results["d1_c3_zero_copy"] = "PASS"

            boot2.clean_shutdown(timeout=15.0)
        except Exception:
            boot2.clean_shutdown(timeout=15.0)
            raise
    finally:
        if not args.keep_work_disks and work_disk_dir.exists():
            shutil.rmtree(work_disk_dir, ignore_errors=True)

    verify_medium_integrity_and_no_adb()
    results["adb_processes"] = "0"
    results["result"] = "PASS"
    summary_text = "\n".join(f"{k}={v}" for k, v in results.items()) + "\n"
    (log_dir / "d1-summary.txt").write_text(summary_text, encoding="utf-8")
    print("\n=== WHP D1 SUMMARY ===\n" + summary_text, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
