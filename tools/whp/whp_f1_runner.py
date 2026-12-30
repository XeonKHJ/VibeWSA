#!/usr/bin/env python3
"""Windows Medium-Integrity WHP F1 acceptance runner:
- Native 4K UHD (3840x2160) & 2K (2560x1440) display resize + 4K zero-copy screenshot + 24-bit DisplayID EDID
- Auto-DPI & DRR-safe max-monitor-refresh detection
- Mouse wheel scroll (Protocol v1.5 kind="scroll")
- Chinese UTF-8 IME direct text commit via headless WsaImeService (Protocol v1.5 kind="text")
- Back key navigation (KEYCODE_BACK = 4)
- Zero Media Foundation codec, zero CPU pixel copy, zero TDR, SELinux Enforcing, 0 wsa_bridge AVC denials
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
from whp_e1_runner import audit_pe_no_mf_codec_imports, query_physical_displays_readonly  # noqa: E402


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-dir", required=True)
    parser.add_argument("--image-dir", required=True)
    parser.add_argument("--log-dir", required=True)
    parser.add_argument("--window-exe", required=True)
    parser.add_argument("--fps", default="auto", help="Target FPS or 'auto' (DRR-safe monitor max)")
    parser.add_argument("--density", default="auto", help="Density DPI or 'auto' (follows monitor DPI)")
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
    display_audit = query_physical_displays_readonly()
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
        "F1",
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
        "physical_display_audit": display_audit,
    }
    try:
        session.start()
        boot_sec = session.wait_for_boot(timeout=240.0)
        results["boot_sec"] = f"{boot_sec:.1f}"
        session.run_sh("stty -echo 2>/dev/null || true", timeout=5.0)
        session.run_sh("wm dismiss-keyguard", timeout=10.0)
        session.run_sh("logcat -c", timeout=10.0)

        # Verify WsaImeService was auto-enabled & selected by WsaBridge
        default_ime = session.run_sh("settings get secure default_input_method", timeout=10.0).splitlines()[-1].strip()
        results["guest_default_ime"] = default_ime
        print(f"[F1] guest default_input_method={default_ime}", flush=True)

        shot_4k = log_dir / "f1-native-4k.png"
        cmd = [
            str(window_exe),
            "--host-guid", session.host_guid,
            "--apk", str(dex_apk),
            "--package", "org.wsa.probe.dex",
            "--activity", ".MainActivity",
            "--extra", "keep_open_on_back=true",
            "--width", "960",
            "--height", "720",
            "--density", str(args.density),
            "--fps", str(args.fps),
            "--connect-wait-seconds", "180",
            "--composition-scale-test",
            "--f1-acceptance",
            "--screenshot", str(shot_4k),
        ]
        print(f"[F1] Launching WinUI 3 host: {' '.join(cmd)}", flush=True)
        t0 = time.time()
        proc = subprocess.run(
            cmd,
            cwd=str(window_exe.parent),
            capture_output=True,
            text=True,
            timeout=300,
        )
        elapsed = time.time() - t0
        (log_dir / "window-f1.stdout.log").write_text(proc.stdout, encoding="utf-8")
        (log_dir / "window-f1.stderr.log").write_text(proc.stderr, encoding="utf-8")
        print(proc.stdout, end="", flush=True)
        if proc.stderr:
            print(proc.stderr, end="", file=sys.stderr, flush=True)

        results["window_exit_code"] = str(proc.returncode)
        results["elapsed_sec"] = f"{elapsed:.1f}"

        summary_kv: dict[str, str] = {}
        for ln in proc.stdout.splitlines():
            if ln.startswith("f1_acceptance_summary "):
                summary_kv.update(parse_kv_line(ln[len("f1_acceptance_summary "):]))
            elif ln.startswith("auto_android_dpi=") or ln.startswith("auto_max_refresh_hz="):
                k, v = ln.split("=", 1)
                results[k.strip()] = v.strip()
        results.update(summary_kv)

        # Always collect guest logcat before evaluating host exit code so failures are diagnosable.
        logs = session.run_sh("logcat -d -s WsaDexProbe:I WsaBridge:I SurfaceFlinger:W SurfaceFlinger:E", timeout=20.0)
        (log_dir / "guest_logcat.txt").write_text(logs + "\n", encoding="utf-8")

        if proc.returncode != 0 or "[f1-acceptance] PASS" not in proc.stdout:
            raise RuntimeError(f"F1 WinUI 3 host failed (rc={proc.returncode})")
        if summary_kv.get("zero_copy_nt_handle") != "true" or summary_kv.get("cpu_pixel_copy_bytes") != "0" or summary_kv.get("mf_codec_loaded") != "false":
            raise RuntimeError(f"F1 zero-copy/zero-codec audit failed: {summary_kv}")
        if summary_kv.get("device_removed_hr") != "0x0":
            raise RuntimeError(f"F1 TDR detected: {summary_kv.get('device_removed_hr')}")
        if summary_kv.get("luid_matched") != "true":
            raise RuntimeError(f"GPU AdapterLuid handshake did not match: {summary_kv}")

        checks = {
            "guest_scroll_ok": bool(re.search(r"F1_SCROLL_OK displayId=[1-9]\d* vScroll=-3\.0", logs)),
            "guest_back_ok": bool(re.search(r"F1_BACK_OK displayId=[1-9]\d*", logs)),
            "guest_chinese_ime_text_ok": "C2_TEXT=你好WSA世界2026" in logs,
            "guest_2k_geometry_ok": bool(re.search(r"C3_GEOMETRY displayId=[1-9]\d* activity=MainActivity width=2560 height=1440", logs)),
            "guest_4k_geometry_ok": bool(re.search(r"C3_GEOMETRY displayId=[1-9]\d* activity=MainActivity width=3840 height=2160", logs)),
        }
        for k, ok in checks.items():
            results[k] = "PASS" if ok else "FAIL"
            print(f"[F1 guest] {k}={'PASS' if ok else 'FAIL'}", flush=True)
        failed = [k for k, ok in checks.items() if not ok]
        if failed:
            raise RuntimeError(f"F1 guest logcat checks failed: {failed}")

        # Verify SELinux & 0 AVC denials (including for WsaImeService!)
        enforce = session.run_sh("getenforce", timeout=10.0).splitlines()[-1].strip()
        avc_bridge = session.run_sh("su 0 dmesg | grep -i 'avc: denied' | grep -i wsa_bridge || true", timeout=15.0).strip()
        rem_displays = session.run_sh("dumpsys display | grep -c 'mDisplayId=[1-9]' || true", timeout=15.0).splitlines()[-1].strip()
        results["guest_remaining_secondary_displays"] = rem_displays
        results["guest_getenforce"] = enforce
        results["wsa_bridge_avc_denials"] = "0" if not avc_bridge else str(len(avc_bridge.splitlines()))
        if enforce != "Enforcing" or avc_bridge:
            raise RuntimeError(f"F1 SELinux audit failed: enforce={enforce}, avc={avc_bridge}")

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

    verify_medium_integrity_and_no_adb()
    results["result"] = "PASS"
    summary_text = "\n".join(f"{k}={v}" for k, v in results.items()) + "\n"
    (log_dir / "f1-summary.txt").write_text(summary_text, encoding="utf-8")
    print("\n=== WHP F1 SUMMARY ===\n" + summary_text, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
