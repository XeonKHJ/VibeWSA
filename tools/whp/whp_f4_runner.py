#!/usr/bin/env python3
"""Windows Medium-Integrity WHP F4 acceptance runner (Protocol v1.7):
- Native single-finger drag, 2-finger pinch-zoom (binary FastTouchMove), 3-finger concurrent touch
- Stylus pen pressure, tilt, and eraser (SOURCE_STYLUS | SOURCE_TOUCHSCREEN, TOOL_TYPE_STYLUS/ERASER)
- Multi-touch ACTION_CANCEL recovery (no stuck touch contacts)
- Seamless Touch <-> Mouse/Scroll switching
- Dual-window touch isolation (zero cross-window touch/stylus leak between MainActivity & LockedActivity)
- Medium Integrity, 0 ADB, 0 MF codecs, 0 CPU pixel copy, 0 TDR, SELinux Enforcing, 0 wsa_bridge AVC
"""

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
from whp_c2_runner import parse_kv_line, verify_medium_integrity_and_no_adb  # noqa: E402
from whp_e1_runner import audit_pe_no_mf_codec_imports  # noqa: E402


TOUCH_RE = re.compile(
    r"F4_TOUCH\s+activity=(\S+)\s+displayId=(\d+)\s+action=(\S+)\s+actionIndex=(\d+)\s+"
    r"count=(\d+)\s+source=0x([0-9a-fA-F]+)\s+tool0=(\d+)\s+pressure0=([0-9.]+)\s+"
    r"tilt0=([0-9.]+)\s+major0=([0-9.]+)\s+span=([0-9.]+)"
)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-dir", required=True)
    parser.add_argument("--image-dir", required=True)
    parser.add_argument("--log-dir", required=True)
    parser.add_argument("--window-exe", required=True)
    parser.add_argument("--skip-sha-verify", action="store_true")
    parser.add_argument("--keep-work-disks", action="store_true")
    args = parser.parse_args()

    runtime_dir = Path(args.runtime_dir).resolve()
    image_dir = Path(args.image_dir).resolve()
    log_dir = Path(args.log_dir).resolve()
    window_exe = Path(args.window_exe).resolve()
    log_dir.mkdir(parents=True, exist_ok=True)

    verify_medium_integrity_and_no_adb()
    pe_imports = audit_pe_no_mf_codec_imports(window_exe)
    if not args.skip_sha_verify:
        verify_sha256sums(image_dir)

    dex_apk = image_dir / "apks" / "WsaDexProbe.apk"
    if not dex_apk.is_file():
        raise SystemExit(f"Missing WsaDexProbe.apk: {dex_apk}")

    work_disk_dir = log_dir / "work-disks"
    prepare_sparse_disks(image_dir, work_disk_dir)

    session = WhpGuestSession(
        runtime_dir,
        image_dir,
        log_dir / "vm",
        "F4",
        disk_dir=work_disk_dir,
        enable_zerocopy=True,
        cpus=4,
        mem_mb=4096,
        no_console=False,
    )
    results: dict[str, str] = {
        "token_integrity": "Medium(S-1-16-8192)",
        "adb_processes": "0",
        "pe_imports_count": str(len(pe_imports)),
        "pe_mf_codec_imports": "0",
    }
    try:
        session.start()
        boot_sec = session.wait_for_boot(timeout=240.0)
        results["boot_sec"] = f"{boot_sec:.1f}"
        session.run_sh("stty -echo 2>/dev/null || true", timeout=5.0)
        session.run_sh("wm dismiss-keyguard", timeout=10.0)
        session.run_sh("logcat -c", timeout=10.0)

        cmd = [
            str(window_exe),
            "--host-guid", session.host_guid,
            "--apk", str(dex_apk),
            "--package", "org.wsa.probe.dex",
            "--activity", ".MainActivity",
            "--second-activity", ".LockedActivity",
            "--width", "720",
            "--height", "1080",
            "--second-width", "640",
            "--second-height", "960",
            "--connect-wait-seconds", "180",
            "--f4-acceptance",
        ]
        print(f"[F4] Launching WinUI 3 host: {' '.join(cmd)}", flush=True)
        t0 = time.time()
        proc = subprocess.run(
            cmd,
            cwd=str(window_exe.parent),
            capture_output=True,
            text=True,
            timeout=240,
        )
        elapsed = time.time() - t0
        (log_dir / "window-f4.stdout.log").write_text(proc.stdout, encoding="utf-8")
        (log_dir / "window-f4.stderr.log").write_text(proc.stderr, encoding="utf-8")
        print(proc.stdout, end="", flush=True)
        if proc.stderr:
            print(proc.stderr, file=sys.stderr, end="", flush=True)
        results["window_exit_code"] = str(proc.returncode)
        results["elapsed_sec"] = f"{elapsed:.1f}"

        summary_kv: dict[str, str] = {}
        for line in proc.stdout.splitlines():
            if line.startswith("f4_acceptance_summary "):
                summary_kv.update(parse_kv_line(line))
        results.update(summary_kv)
        d1 = int(summary_kv.get("display1", "0"))
        d2 = int(summary_kv.get("display2", "0"))

        logcat = session.run_sh("logcat -d -s WsaDexProbe", timeout=15.0)
        (log_dir / "guest_logcat.txt").write_text(logcat, encoding="utf-8")

        events = []
        for m in TOUCH_RE.finditer(logcat):
            events.append({
                "activity": m.group(1),
                "displayId": int(m.group(2)),
                "action": m.group(3),
                "actionIndex": int(m.group(4)),
                "count": int(m.group(5)),
                "source": int(m.group(6), 16),
                "tool0": int(m.group(7)),
                "pressure0": float(m.group(8)),
                "tilt0": float(m.group(9)),
                "major0": float(m.group(10)),
                "span": float(m.group(11)),
            })

        w1_ev = [e for e in events if e["displayId"] == d1 and e["activity"] == "MainActivity"]
        w2_ev = [e for e in events if e["displayId"] == d2 and e["activity"] == "LockedActivity"]
        results["w1_touch_events"] = str(len(w1_ev))
        results["w2_touch_events"] = str(len(w2_ev))

        # 1. Single-finger drag on W1
        w1_single = any(
            e["count"] == 1 and e["tool0"] == 1 and e["action"] == "ACTION_MOVE" for e in w1_ev
        )
        # 2. Two-finger pinch-zoom span expansion on W1 (120px -> 420px)
        w1_pinch_spans = [e["span"] for e in w1_ev if e["count"] == 2 and e["span"] > 0.0]
        min_span = min(w1_pinch_spans) if w1_pinch_spans else 0.0
        max_span = max(w1_pinch_spans) if w1_pinch_spans else 0.0
        w1_pinch_ok = (
            any(e["action"].startswith("ACTION_POINTER_DOWN") and e["count"] == 2 for e in w1_ev)
            and any(e["action"].startswith("ACTION_POINTER_UP") and e["count"] == 2 for e in w1_ev)
            and min_span > 0.0
            and max_span >= min_span + 200.0
        )
        results["w1_pinch_min_span_px"] = f"{min_span:.1f}"
        results["w1_pinch_max_span_px"] = f"{max_span:.1f}"
        # 3. Three-finger concurrent multi-touch on W1
        w1_three_ok = (
            any(e["action"].startswith("ACTION_POINTER_DOWN") and e["count"] == 3 and e["actionIndex"] == 2 for e in w1_ev)
            and any(e["action"] == "ACTION_MOVE" and e["count"] == 3 for e in w1_ev)
        )
        # 4. Stylus pressure & tilt + eraser on W1
        w1_stylus_ok = any(
            e["tool0"] == 2 and (e["source"] & 0x4000) != 0 and e["pressure0"] >= 0.70 and e["tilt0"] >= 0.40
            for e in w1_ev
        )
        w1_stylus_move_ok = any(
            e["tool0"] == 2 and e["action"] == "ACTION_MOVE" and e["pressure0"] >= 0.85
            for e in w1_ev
        )
        w1_eraser_ok = any(e["tool0"] == 4 and e["action"] == "ACTION_DOWN" for e in w1_ev)
        # 5. ACTION_CANCEL on W1
        w1_cancel_ok = any(e["action"] == "ACTION_CANCEL" for e in w1_ev)
        # 6. Seamless mouse scroll after touch on W1
        w1_scroll_ok = bool(re.search(rf"F1_SCROLL_OK\s+displayId={d1}\s+vScroll=-2\.5", logcat))
        # 7. Dual-window isolation: W2 received its OWN 2-finger pinch (span >= 300), and ZERO stylus/3-finger/cancel!
        w2_own_pinch_ok = any(e["count"] == 2 and e["span"] >= 300.0 for e in w2_ev)
        w2_zero_leak_ok = (
            not any(e["tool0"] in (2, 4) for e in w2_ev)
            and not any(e["count"] >= 3 for e in w2_ev)
            and not any(e["action"] == "ACTION_CANCEL" for e in w2_ev)
        )

        guest_checks = {
            "guest_single_finger_drag": w1_single,
            "guest_two_finger_pinch_zoom": w1_pinch_ok,
            "guest_three_finger_multitouch": w1_three_ok,
            "guest_stylus_pressure_tilt": w1_stylus_ok and w1_stylus_move_ok,
            "guest_stylus_eraser": w1_eraser_ok,
            "guest_touch_cancel": w1_cancel_ok,
            "guest_touch_mouse_switch_scroll": w1_scroll_ok,
            "guest_w2_own_pinch": w2_own_pinch_ok,
            "guest_zero_cross_window_leak": w2_zero_leak_ok,
        }
        for k, v in guest_checks.items():
            results[k] = "PASS" if v else "FAIL"
            print(f"[F4 guest] {k}={results[k]}", flush=True)

        getenforce = session.run_sh("getenforce", timeout=10.0).splitlines()[-1].strip()
        avc_raw = session.run_sh(
            "su 0 dmesg | grep -i 'avc: denied' | grep -i wsa_bridge || true", timeout=15.0
        )
        avc_lines = [ln for ln in avc_raw.splitlines() if "avc:" in ln and "wsa_bridge" in ln]
        results["guest_getenforce"] = getenforce
        results["wsa_bridge_avc_denials"] = str(len(avc_lines))

        shutdown_rc = session.clean_shutdown(timeout=60.0)
        results["shutdown_rc"] = str(shutdown_rc)

        klog = log_dir / "vm" / "kernel_hvc0.log"
        klog_avcs = []
        if klog.is_file():
            ktxt = klog.read_text(encoding="utf-8", errors="replace")
            klog_avcs = [ln for ln in ktxt.splitlines() if "avc: denied" in ln and "wsa_bridge" in ln]
        results["kernel_log_bridge_avc_denials"] = str(len(klog_avcs))

        proto_str = summary_kv.get("protocol", "0.0")
        proto_parts = tuple(int(x) for x in proto_str.split(".")[:2]) if "." in proto_str else (0, 0)
        ok = (
            proc.returncode == 0
            and summary_kv.get("result") == "PASS"
            and proto_parts >= (1, 7)
            and summary_kv.get("luid_matched") == "true"
            and all(guest_checks.values())
            and getenforce == "Enforcing"
            and len(avc_lines) == 0
            and len(klog_avcs) == 0
            and shutdown_rc == 0
        )
        results["result"] = "PASS" if ok else "FAIL"

        summary_text = "\n".join(f"{k}={v}" for k, v in results.items()) + "\n"
        (log_dir / "f4-summary.txt").write_text(summary_text, encoding="utf-8")
        print("\n=== WHP F4 SUMMARY ===", flush=True)
        print(summary_text, end="", flush=True)
        return 0 if ok else 1
    except Exception:
        session.clean_shutdown(timeout=15.0)
        raise
    finally:
        if not args.keep_work_disks:
            shutil.rmtree(work_disk_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
