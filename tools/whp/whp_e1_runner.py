#!/usr/bin/env python3
"""Windows Medium-Integrity WHP E1 high-refresh (60/120 Hz) + heavy 3D multi-window VRAM stress & audit."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from whp_b2_runner import WhpGuestSession, verify_sha256sums  # noqa: E402
from whp_c1_runner import prepare_sparse_disks  # noqa: E402
from whp_c2_runner import parse_kv_line, verify_medium_integrity_and_no_adb  # noqa: E402


def audit_pe_no_mf_codec_imports(exe_path: Path) -> list[str]:
    """Parse PE32+ import directory in pure Python and verify zero Media Foundation / AVC codec DLL imports."""
    data = exe_path.read_bytes()
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off : pe_off + 4] != b"PE\x00\x00":
        raise RuntimeError(f"Not a valid PE file: {exe_path}")
    num_sec = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe_off + 20)[0]
    opt_off = pe_off + 24
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic != 0x20B:  # PE32+
        raise RuntimeError(f"Unexpected PE magic 0x{magic:x} in {exe_path}")
    imp_rva, imp_size = struct.unpack_from("<II", data, opt_off + 112 + 8)  # DataDirectory[1] = Import
    sec_off = opt_off + opt_size
    sections = []
    for i in range(num_sec):
        s = sec_off + i * 40
        vsize, vaddr, rsize, rptr = struct.unpack_from("<IIII", data, s + 8)
        sections.append((vaddr, max(vsize, rsize), rptr))

    def rva_to_off(rva: int) -> int:
        for vaddr, span, rptr in sections:
            if vaddr <= rva < vaddr + span:
                return rptr + (rva - vaddr)
        raise RuntimeError(f"RVA 0x{rva:x} not mapped in {exe_path}")

    imports: list[str] = []
    if imp_rva and imp_size:
        off = rva_to_off(imp_rva)
        while True:
            orig_first, ts, fwd, name_rva, first = struct.unpack_from("<IIIII", data, off)
            if name_rva == 0:
                break
            name_off = rva_to_off(name_rva)
            end = data.index(b"\x00", name_off)
            imports.append(data[name_off:end].decode("ascii", errors="replace").lower())
            off += 20

    forbidden = ("mfplat.dll", "mfcore.dll", "mf.dll", "mfreadwrite.dll", "msmpeg2vdec.dll", "evr.dll")
    found = [dll for dll in imports if dll in forbidden]
    if found:
        raise RuntimeError(f"Forbidden Media Foundation codec DLL imports in {exe_path.name}: {found}")
    print(f"PE AUDIT OK  {exe_path.name} ({len(imports)} imported DLLs, 0 Media Foundation codec DLLs)", flush=True)
    return imports


def query_physical_displays_readonly() -> str:
    """Read-only query of active display devices & refresh rates (never modifies display config)."""
    ps = (
        "$vc = Get-CimInstance Win32_VideoController | ForEach-Object { "
        "\"$($_.Name):$($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution)@$($_.CurrentRefreshRate)Hz\" }; "
        "$mon = Get-CimInstance -Namespace root\\wmi -ClassName WmiMonitorID -ErrorAction SilentlyContinue | ForEach-Object { "
        "$n = ($_.UserFriendlyName | Where-Object { $_ -ne 0 } | ForEach-Object { [char]$_ }) -join ''; "
        "\"$n(Active=$($_.Active))\" }; "
        "Write-Output (\"VC=\" + ($vc -join ';') + \" | MON=\" + ($mon -join ';'))"
    )
    try:
        out = subprocess.check_output(["powershell.exe", "-NoProfile", "-Command", ps], text=True, timeout=20).strip()
        print(f"DISPLAY AUDIT  {out}", flush=True)
        return out
    except Exception as e:
        return f"query_error={e}"


def run_3d_bench(
    window_exe: Path,
    host_guid: str,
    apk_path: Path | None,
    fps: int,
    duration: int,
    log_dir: Path,
    skip_install: bool,
) -> dict[str, str]:
    shot = log_dir / f"e1-3d-{fps}hz.png"
    cmd = [
        str(window_exe),
        "--host-guid", host_guid,
        "--package", "org.wsa.probe.nativeprobe",
        "--activity", ".MainActivity",
        "--extra", "continuous_3d=true",
        "--width", "960",
        "--height", "720",
        "--density", "240",
        "--fps", str(fps),
        "--duration-seconds", str(duration),
        "--connect-wait-seconds", "180",
        "--acceptance",
        "--screenshot", str(shot),
        "--screenshot-delay-seconds", "2",
    ]
    if skip_install:
        cmd.append("--skip-install")
    else:
        assert apk_path is not None
        cmd.extend(["--apk", str(apk_path)])

    if shot.exists():
        shot.unlink()
    print(f"[E1 {fps}Hz 3D] Running: {' '.join(cmd)}", flush=True)
    proc = subprocess.Popen(
        cmd,
        cwd=str(window_exe.parent),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    cpu_samples: list[float] = []
    def sample_cpu_sec() -> float:
        ps = (
            "$c=(Get-Process -Name crosvm,wsa-window-host,wsa-c2-window -ErrorAction SilentlyContinue | Measure-Object CPU -Sum).Sum; "
            "if($null -eq $c){0}else{[math]::Round($c,3)}"
        )
        try:
            return float(subprocess.check_output(["powershell.exe", "-NoProfile", "-Command", ps], text=True, timeout=10).strip())
        except Exception:
            return -1.0

    # Sample total crosvm+window CPU seconds strictly inside the 10s steady-state benchmark window
    # (which starts 2s after the acceptance screenshot is written).
    c0, t0 = -1.0, 0.0
    deadline = time.time() + duration + 240
    while proc.poll() is None and time.time() < deadline:
        if c0 < 0:
            if shot.is_file() and shot.stat().st_size > 0:
                time.sleep(2.5)
                if proc.poll() is None:
                    c0 = sample_cpu_sec()
                    t0 = time.time()
            else:
                time.sleep(0.5)
        elif (time.time() - t0) >= max(4.0, duration - 4.0):
            c1 = sample_cpu_sec()
            dt = time.time() - t0
            if c1 >= c0 and dt > 0:
                ncpu = max(os.cpu_count() or 1, 1)
                cpu_samples.append(100.0 * (c1 - c0) / (dt * ncpu))
            break
        else:
            time.sleep(0.5)
    stdout_text, stderr_text = proc.communicate(timeout=max(30, int(deadline - time.time())))
    (log_dir / f"e1-3d-{fps}hz.stdout.log").write_text(stdout_text, encoding="utf-8")
    (log_dir / f"e1-3d-{fps}hz.stderr.log").write_text(stderr_text, encoding="utf-8")
    print(stdout_text, end="", flush=True)
    if stderr_text:
        print(stderr_text, end="", file=sys.stderr, flush=True)

    if proc.returncode != 0 or "[acceptance] PASS" not in stdout_text:
        raise RuntimeError(f"E1 {fps}Hz 3D benchmark failed (rc={proc.returncode})")
    kv: dict[str, str] = {}
    for ln in stdout_text.splitlines():
        if ln.startswith("acceptance_summary "):
            kv.update(parse_kv_line(ln[len("acceptance_summary "):]))
    if cpu_samples:
        kv["host_cpu_pct"] = f"{cpu_samples[0]:.1f}"
    presented_fps = float(kv.get("presented_fps", "0"))
    target_min = fps * 0.98
    print(f"[E1 {fps}Hz 3D] presented_fps={presented_fps:.2f} (gate >= {target_min:.2f})", flush=True)
    if presented_fps < target_min:
        raise RuntimeError(f"E1 {fps}Hz frame rate gate failed: {presented_fps:.2f} < {target_min:.2f}")
    if kv.get("zero_copy_nt_handle") != "true" or kv.get("cpu_pixel_copy_bytes") != "0" or kv.get("mf_codec_loaded") != "false":
        raise RuntimeError(f"E1 {fps}Hz zero-copy/zero-codec check failed: {kv}")
    if kv.get("device_removed_hr") != "0x0":
        raise RuntimeError(f"E1 {fps}Hz GPU TDR detected: {kv.get('device_removed_hr')}")
    return kv


def run_3d_stress(
    window_exe: Path,
    host_guid: str,
    cycles: int,
    log_dir: Path,
) -> dict[str, str]:
    cmd = [
        str(window_exe),
        "--host-guid", host_guid,
        "--skip-install",
        "--package", "org.wsa.probe.nativeprobe",
        "--activity", ".MainActivity",
        "--second-activity", ".MainActivity",
        "--extra", "continuous_3d=true",
        "--width", "720",
        "--height", "720",
        "--density", "240",
        "--fps", "60",
        "--second-width", "720",
        "--second-height", "720",
        "--second-density", "240",
        "--second-fps", "60",
        "--stress-cycles", str(cycles),
        "--connect-wait-seconds", "180",
    ]
    print(f"[E1 Stress {cycles} cycles] Running: {' '.join(cmd)}", flush=True)
    proc = subprocess.run(
        cmd,
        cwd=str(window_exe.parent),
        capture_output=True,
        text=True,
        timeout=cycles * 90 + 240,
    )
    (log_dir / "e1-stress.stdout.log").write_text(proc.stdout, encoding="utf-8")
    (log_dir / "e1-stress.stderr.log").write_text(proc.stderr, encoding="utf-8")
    print(proc.stdout, end="", flush=True)
    if proc.stderr:
        print(proc.stderr, end="", file=sys.stderr, flush=True)

    kv: dict[str, str] = {}
    for ln in proc.stdout.splitlines():
        if ln.startswith("e1_stress_summary "):
            kv.update(parse_kv_line(ln[len("e1_stress_summary "):]))
    if proc.returncode != 0 or kv.get("result") != "PASS":
        raise RuntimeError(f"E1 multi-window 3D stress failed (rc={proc.returncode}, kv={kv})")
    return kv


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-dir", required=True)
    parser.add_argument("--image-dir", required=True)
    parser.add_argument("--log-dir", required=True)
    parser.add_argument("--window-exe", required=True)
    parser.add_argument("--duration-seconds", type=int, default=10)
    parser.add_argument("--stress-cycles", type=int, default=6)
    parser.add_argument("--skip-sha-verify", action="store_true")
    parser.add_argument("--no-console", action="store_true")
    parser.add_argument("--keep-work-disks", action="store_true")
    args = parser.parse_args()

    runtime_dir = Path(args.runtime_dir).resolve()
    image_dir = Path(args.image_dir).resolve()
    log_dir = Path(args.log_dir).resolve()
    window_exe = Path(args.window_exe).resolve()
    log_dir.mkdir(parents=True, exist_ok=True)

    verify_medium_integrity_and_no_adb()
    pe_imports = audit_pe_no_mf_codec_imports(window_exe)
    display_audit = query_physical_displays_readonly()
    if not args.skip_sha_verify:
        verify_sha256sums(image_dir)

    native_apk = image_dir / "apks" / "WsaNativeProbe.apk"
    if not native_apk.is_file():
        raise SystemExit(f"Missing WsaNativeProbe.apk: {native_apk}")

    work_disk_dir = log_dir / "work-disks"
    prepare_sparse_disks(image_dir, work_disk_dir)

    session = WhpGuestSession(
        runtime_dir, image_dir, log_dir / "vm", "E1",
        disk_dir=work_disk_dir, enable_zerocopy=True, cpus=4, mem_mb=4096, no_console=args.no_console,
    )
    results: dict[str, str] = {
        "token_integrity": "Medium(S-1-16-8192)",
        "adb_processes": "0",
        "pe_imports_count": str(len(pe_imports)),
        "pe_mf_codec_imports": "0",
        "physical_display_audit": display_audit,
    }
    try:
        session.start()
        if not args.no_console:
            boot_sec = session.wait_for_boot(timeout=240.0)
            results["boot_sec"] = f"{boot_sec:.1f}"
            session.run_sh("stty -echo 2>/dev/null || true", timeout=5.0)
            session.run_sh("wm dismiss-keyguard", timeout=10.0)

        # 1) 60 Hz continuous OpenGL ES 3D zero-copy benchmark
        b60 = run_3d_bench(window_exe, session.host_guid, native_apk, 60, args.duration_seconds, log_dir, skip_install=False)
        for k in ("presented_fps", "handoff_p50_ms", "handoff_p95_ms", "drop_rate", "dwm_refresh_hz", "vram_peak_mb", "working_set_mb", "host_cpu_pct"):
            results[f"bench60_{k}"] = b60.get(k, "")

        # 2) 120 Hz continuous OpenGL ES 3D zero-copy benchmark
        b120 = run_3d_bench(window_exe, session.host_guid, None, 120, args.duration_seconds, log_dir, skip_install=True)
        for k in ("presented_fps", "handoff_p50_ms", "handoff_p95_ms", "drop_rate", "vram_peak_mb", "working_set_mb", "host_cpu_pct"):
            results[f"bench120_{k}"] = b120.get(k, "")

        # 3) Multi-window concurrent 3D resize / close / reopen VRAM leak stress
        stress = run_3d_stress(window_exe, session.host_guid, args.stress_cycles, log_dir)
        for k in ("cycles", "vram_baseline_mb", "vram_after_cycles_mb", "vram_peak_mb", "vram_after_close_mb", "vram_delta_mb", "ws_baseline_mb", "ws_after_close_mb", "device_removed_hr"):
            results[f"stress_{k}"] = stress.get(k, "")

        if not args.no_console:
            enforce = session.run_sh("getenforce", timeout=10.0).splitlines()[-1].strip()
            avc = session.run_sh("su 0 dmesg | grep -i 'avc: denied' | grep -i wsa_bridge || true", timeout=15.0).strip()
            results["guest_getenforce"] = enforce
            results["wsa_bridge_avc_denials"] = "0" if not avc else str(len(avc.splitlines()))
            if enforce != "Enforcing" or avc:
                raise RuntimeError(f"E1 SELinux audit failed: enforce={enforce}, avc={avc}")

        rc_shut = session.clean_shutdown(timeout=60.0)
        results["shutdown_rc"] = str(rc_shut)
    except Exception:
        session.clean_shutdown(timeout=15.0)
        raise
    finally:
        if not args.keep_work_disks and work_disk_dir.exists():
            shutil.rmtree(work_disk_dir, ignore_errors=True)

    verify_medium_integrity_and_no_adb()
    results["zero_copy_nt_handle"] = "true"
    results["cpu_pixel_copy_bytes"] = "0"
    results["mf_codec_loaded"] = "false"
    results["result"] = "PASS"
    summary_text = "\n".join(f"{k}={v}" for k, v in results.items()) + "\n"
    (log_dir / "e1-summary.txt").write_text(summary_text, encoding="utf-8")
    print("\n=== WHP E1 SUMMARY ===\n" + summary_text, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
