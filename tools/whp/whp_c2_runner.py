#!/usr/bin/env python3
"""Windows Medium-Integrity WHP C2 & C3 zero-copy WinUI 3 acceptance runner (zero ADB, zero H.264)."""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from whp_b2_runner import WhpGuestSession, verify_sha256sums  # noqa: E402
from whp_c1_runner import prepare_sparse_disks  # noqa: E402


def verify_medium_integrity_and_no_adb() -> None:
    groups_out = subprocess.check_output(["whoami.exe", "/groups"], text=True)
    has_medium = "S-1-16-8192" in groups_out
    admin_deny = ("S-1-5-32-544" not in groups_out) or (
        "deny only" in groups_out.lower() and "S-1-5-32-544" in groups_out
    )
    if not (has_medium and admin_deny):
        raise SystemExit(f"WHP C2/C3 runner MUST execute at Medium Integrity (non-admin)!\n{groups_out}")
    print("TOKEN OK  Medium Integrity (S-1-16-8192, Administrators=deny-only)", flush=True)

    tasklist = subprocess.check_output(["tasklist.exe", "/FI", "IMAGENAME eq adb.exe"], text=True)
    if "adb.exe" in tasklist.lower():
        raise SystemExit(f"Found running adb.exe process before acceptance:\n{tasklist}")
    print("ADB CHECK OK  0 adb.exe processes running", flush=True)


def parse_kv_line(line: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for tok in line.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def verify_c2_guest_logs(session: WhpGuestSession, log_dir: Path, results: dict[str, str]) -> None:
    logs = session.run_sh("logcat -d -s WsaDexProbe:I WsaBridge:I", timeout=20.0)
    (log_dir / "guest_logcat.txt").write_text(logs + "\n", encoding="utf-8")

    ptr_matches = re.findall(r"C2_POINTER_OK displayId=(\d+)", logs)
    ptr_non_zero = [int(d) for d in ptr_matches if int(d) > 0]
    has_text = "C2_TEXT=C2_OK" in logs
    has_landscape = bool(re.search(r"C3_GEOMETRY displayId=[1-9]\d* activity=MainActivity width=896 height=704 .*orientation=landscape", logs))
    has_zero_codec_bridge = "bound window" in logs and "zero-copy" in logs
    results["guest_c2_pointer_displays"] = ",".join(str(x) for x in sorted(set(ptr_non_zero))) or "NONE"
    results["guest_c2_text_ok"] = str(has_text)
    results["guest_c2_native_resize_896x704"] = str(has_landscape)
    results["guest_c2_bridge_hw_display"] = str(has_zero_codec_bridge)
    print(
        f"[C2 guest] pointer_displays={results['guest_c2_pointer_displays']} "
        f"text_ok={has_text} native_resize_896x704={has_landscape}",
        flush=True,
    )
    if not ptr_non_zero:
        raise RuntimeError("Guest logcat missing C2_POINTER_OK on displayId > 0")
    if not has_text:
        raise RuntimeError("Guest logcat missing C2_TEXT=C2_OK")
    if not has_landscape:
        raise RuntimeError("Guest logcat missing C3_GEOMETRY native 896x704 landscape resize event")

    # Verify probe task & secondary display cleaned up
    rem_tasks = session.run_sh("dumpsys activity activities | grep -c 'org.wsa.probe.dex' || true", timeout=15.0).splitlines()[-1].strip()
    rem_displays = session.run_sh("dumpsys display | grep -c 'mDisplayId=[1-9]' || true", timeout=15.0).splitlines()[-1].strip()
    enforce = session.run_sh("getenforce", timeout=10.0).splitlines()[-1].strip()
    avc_bridge = session.run_sh("su 0 dmesg | grep -i 'avc: denied' | grep -i wsa_bridge || true", timeout=15.0).strip()
    results["guest_remaining_probe_tasks"] = rem_tasks
    results["guest_remaining_secondary_displays"] = rem_displays
    results["guest_getenforce"] = enforce
    results["wsa_bridge_avc_denials"] = "0" if not avc_bridge else str(len(avc_bridge.splitlines()))
    print(
        f"[C2 guest] remaining_tasks={rem_tasks} secondary_displays={rem_displays} "
        f"getenforce={enforce} wsa_bridge_avc_denials={results['wsa_bridge_avc_denials']}",
        flush=True,
    )
    if enforce != "Enforcing" or avc_bridge:
        raise RuntimeError(f"SELinux audit failed: enforce={enforce}, avc={avc_bridge}")


def verify_c3_guest_logs(session: WhpGuestSession, log_dir: Path, results: dict[str, str], d1: int, d2: int) -> None:
    logs = session.run_sh("logcat -d -s WsaDexProbe:I WsaBridge:I", timeout=20.0)
    (log_dir / "guest_logcat.txt").write_text(logs + "\n", encoding="utf-8")

    def has_line(pat: str) -> bool:
        return re.search(pat, logs) is not None

    # Strict input isolation checks: window 1 (MainActivity, d1) vs window 2 (LockedActivity, d2)
    checks = {
        "w1_c3_one": has_line(rf"C3_TEXT=C3_ONE displayId={d1} activity=MainActivity"),
        "w1_c3_resized": has_line(rf"C3_TEXT=C3_RESIZED displayId={d1} activity=MainActivity"),
        "w1_c3_survivor": has_line(rf"C3_TEXT=C3_SURVIVOR displayId={d1} activity=MainActivity"),
        "w2_c3_two": has_line(rf"C3_TEXT=C3_TWO displayId={d2} activity=LockedActivity"),
        "w2_c3_locked": has_line(rf"C3_TEXT=C3_LOCKED displayId={d2} activity=LockedActivity"),
        "no_cross_w1_in_w2": not has_line(rf"C3_TEXT=C3_(ONE|RESIZED|SURVIVOR) displayId={d2}"),
        "no_cross_w2_in_w1": not has_line(rf"C3_TEXT=C3_(TWO|LOCKED) displayId={d1}"),
        "w1_responsive_landscape": has_line(rf"C3_GEOMETRY displayId={d1} activity=MainActivity width=896 height=704 .*orientation=landscape"),
        "w2_locked_stays_portrait": (
            has_line(rf"C3_GEOMETRY displayId={d2} activity=LockedActivity .*displayWidth=896 displayHeight=592 .*orientation=portrait")
            or has_line(rf"C3_GEOMETRY displayId={d2} activity=LockedActivity width=592 height=896 displayWidth=592 displayHeight=896 .*orientation=portrait")
        ),
    }
    for k, ok in checks.items():
        results[f"guest_{k}"] = "PASS" if ok else "FAIL"
        print(f"[C3 guest] {k}={'PASS' if ok else 'FAIL'}", flush=True)
    failed = [k for k, ok in checks.items() if not ok]
    if failed:
        raise RuntimeError(f"C3 guest isolation/geometry checks failed: {failed}")

    rem_displays = session.run_sh("dumpsys display | grep -c 'mDisplayId=[1-9]' || true", timeout=15.0).splitlines()[-1].strip()
    enforce = session.run_sh("getenforce", timeout=10.0).splitlines()[-1].strip()
    avc_bridge = session.run_sh("su 0 dmesg | grep -i 'avc: denied' | grep -i wsa_bridge || true", timeout=15.0).strip()
    results["guest_remaining_secondary_displays"] = rem_displays
    results["guest_getenforce"] = enforce
    results["wsa_bridge_avc_denials"] = "0" if not avc_bridge else str(len(avc_bridge.splitlines()))
    if enforce != "Enforcing" or avc_bridge:
        raise RuntimeError(f"SELinux audit failed: enforce={enforce}, avc={avc_bridge}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("c2", "c3"), required=True)
    parser.add_argument("--runtime-dir", required=True)
    parser.add_argument("--image-dir", required=True)
    parser.add_argument("--log-dir", required=True)
    parser.add_argument("--window-exe", required=True)
    parser.add_argument("--apk", default="")
    parser.add_argument("--package", default="org.wsa.probe.dex")
    parser.add_argument("--fps", type=int, default=60)
    parser.add_argument("--duration-seconds", type=int, default=10)
    parser.add_argument("--wait-seconds", type=int, default=180)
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
    if not args.skip_sha_verify:
        verify_sha256sums(image_dir)

    apk_path = Path(args.apk).resolve() if args.apk else (image_dir / "apks" / "WsaDexProbe.apk")
    if not apk_path.is_file():
        raise SystemExit(f"Missing probe APK: {apk_path}")
    if not window_exe.is_file():
        raise SystemExit(f"Missing wsa-window-host.exe: {window_exe}")

    work_disk_dir = log_dir / "work-disks"
    prepare_sparse_disks(image_dir, work_disk_dir)
    print(f"Prepared immutable sparse work disks in {work_disk_dir}", flush=True)

    label = args.mode.upper()
    session = WhpGuestSession(
        runtime_dir,
        image_dir,
        log_dir / "vm",
        label,
        disk_dir=work_disk_dir,
        enable_zerocopy=True,
        cpus=4,
        mem_mb=4096,
        no_console=args.no_console,
    )
    results: dict[str, str] = {
        "mode": args.mode,
        "token_integrity": "Medium(S-1-16-8192)",
        "adb_processes": "0",
    }

    try:
        session.start()
        if not args.no_console:
            boot_sec = session.wait_for_boot(timeout=240.0)
            results["boot_sec"] = f"{boot_sec:.1f}"
            print(f"[{label}] Guest booted in {boot_sec:.1f}s", flush=True)
            session.run_sh("stty -echo 2>/dev/null || true", timeout=5.0)
            session.run_sh("wm dismiss-keyguard", timeout=10.0)
            session.run_sh("logcat -c", timeout=10.0)

        cmd = [
            str(window_exe),
            "--host-guid", session.host_guid,
            "--apk", str(apk_path),
            "--package", args.package,
            "--fps", str(args.fps),
            "--duration-seconds", str(args.duration_seconds),
            "--connect-wait-seconds", str(args.wait_seconds),
            "--composition-scale-test",
        ]
        if args.mode == "c2":
            shot1 = log_dir / "c2-frame.png"
            cmd.extend([
                "--width", "720",
                "--height", "1080",
                "--density", "320",
                "--acceptance",
                "--screenshot", str(shot1),
            ])
        else:
            shot1 = log_dir / "c3-window1.png"
            shot2 = log_dir / "c3-window2.png"
            cmd.extend([
                "--activity", ".MainActivity",
                "--second-activity", ".LockedActivity",
                "--width", "640",
                "--height", "960",
                "--density", "320",
                "--second-width", "640",
                "--second-height", "960",
                "--second-density", "320",
                "--second-fps", str(args.fps),
                "--c3-acceptance",
                "--screenshot", str(shot1),
                "--second-screenshot", str(shot2),
            ])

        print(f"[{label}] Launching separate WinUI 3 process: {' '.join(cmd)}", flush=True)
        t0 = time.time()
        proc = subprocess.run(
            cmd,
            cwd=str(window_exe.parent),
            capture_output=True,
            text=True,
            timeout=args.wait_seconds + args.duration_seconds + 240,
        )
        elapsed = time.time() - t0
        (log_dir / f"window-{args.mode}.stdout.log").write_text(proc.stdout, encoding="utf-8")
        (log_dir / f"window-{args.mode}.stderr.log").write_text(proc.stderr, encoding="utf-8")
        print(proc.stdout, end="", flush=True)
        if proc.stderr:
            print(proc.stderr, end="", file=sys.stderr, flush=True)

        results["window_exit_code"] = str(proc.returncode)
        results["elapsed_sec"] = f"{elapsed:.1f}"
        results["crosvm_pid"] = str(session.proc.pid if session.proc else 0)

        # Verify zero adb.exe during the entire run
        tasklist2 = subprocess.check_output(["tasklist.exe", "/FI", "IMAGENAME eq adb.exe"], text=True)
        if "adb.exe" in tasklist2.lower():
            raise RuntimeError("adb.exe appeared during acceptance")

        summary_prefix = "acceptance_summary " if args.mode == "c2" else "c3_acceptance_summary "
        pass_marker = "[acceptance] PASS" if args.mode == "c2" else "[c3-acceptance] PASS"
        summary_kv: dict[str, str] = {}
        for ln in proc.stdout.splitlines():
            if ln.startswith(summary_prefix):
                summary_kv.update(parse_kv_line(ln[len(summary_prefix):]))
        results.update(summary_kv)

        if proc.returncode != 0 or pass_marker not in proc.stdout:
            if not args.no_console:
                try:
                    crash = session.run_sh("logcat -d -b crash -t 60 2>/dev/null || true", timeout=10.0)
                    (log_dir / f"guest-crash-{args.mode}.log").write_text(crash + "\n", encoding="utf-8")
                    if crash.strip():
                        print(f"[{label} guest crash log]:\n{crash[:2000]}", flush=True)
                except Exception:
                    pass
            raise RuntimeError(f"{label} WinUI 3 host failed (rc={proc.returncode})")
        if summary_kv.get("zero_copy_nt_handle") != "true":
            raise RuntimeError("Missing zero_copy_nt_handle=true in summary")
        if summary_kv.get("cpu_pixel_copy_bytes") != "0":
            raise RuntimeError(f"Non-zero render-path CPU pixel copy: {summary_kv.get('cpu_pixel_copy_bytes')}")
        if summary_kv.get("mf_codec_loaded") != "false":
            raise RuntimeError(f"Media Foundation codec DLL was loaded: {summary_kv.get('mf_codec_loaded')}")
        if summary_kv.get("device_removed_hr") != "0x0":
            raise RuntimeError(f"GPU device removed/TDR detected: {summary_kv.get('device_removed_hr')}")

        if not args.no_console:
            if args.mode == "c2":
                verify_c2_guest_logs(session, log_dir, results)
            else:
                d1 = int(summary_kv.get("display1", "0"))
                d2 = int(summary_kv.get("display2", "0"))
                verify_c3_guest_logs(session, log_dir, results, d1, d2)

        rc_shut = session.clean_shutdown(timeout=60.0)
        results["shutdown_rc"] = str(rc_shut)
    except Exception:
        session.clean_shutdown(timeout=15.0)
        raise
    finally:
        if not args.keep_work_disks and work_disk_dir.exists():
            shutil.rmtree(work_disk_dir, ignore_errors=True)

    klog = log_dir / "vm" / "kernel_hvc0.log"
    if klog.is_file():
        ktxt = klog.read_text(encoding="utf-8", errors="replace")
        bridge_avcs = [ln for ln in ktxt.splitlines() if "avc: denied" in ln and "wsa_bridge" in ln]
        results["kernel_log_bridge_avc_denials"] = str(len(bridge_avcs))
        if bridge_avcs:
            raise RuntimeError("Found wsa_bridge AVC denials in kernel_hvc0.log:\n" + "\n".join(bridge_avcs[:10]))

    results["result"] = "PASS"
    summary_text = "\n".join(f"{k}={v}" for k, v in results.items()) + "\n"
    (log_dir / f"{args.mode}-summary.txt").write_text(summary_text, encoding="utf-8")
    print(f"\n=== WHP {label} SUMMARY ===\n" + summary_text, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
