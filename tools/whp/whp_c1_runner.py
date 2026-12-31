#!/usr/bin/env python3
"""Windows Medium-Integrity WHP C1 acceptance runner (non-admin named pipe <-> AF_VSOCK, zero ADB)."""

from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
from whp_b2_runner import WhpGuestSession, is_image_os_readonly, verify_sha256sums  # noqa: E402


def prepare_sparse_disks(image_dir: Path, work_disk_dir: Path) -> None:
    work_disk_dir.mkdir(parents=True, exist_ok=True)
    disks_to_copy = ("userdata.img",) if is_image_os_readonly(image_dir) else ("os.img", "userdata.img")
    for disk_name in disks_to_copy:
        src_disk = image_dir / disk_name
        dst_disk = work_disk_dir / disk_name
        if dst_disk.exists():
            dst_disk.unlink()
        dst_disk.write_bytes(b"")
        subprocess.run(
            ["fsutil.exe", "sparse", "setflag", str(dst_disk)],
            check=False,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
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


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-dir", required=True)
    parser.add_argument("--image-dir", required=True)
    parser.add_argument("--log-dir", required=True)
    parser.add_argument("--hostctl", required=True)
    parser.add_argument("--apk", default="")
    parser.add_argument("--package", default="org.wsa.probe.dex")
    parser.add_argument("--wait-seconds", type=int, default=240)
    parser.add_argument("--skip-sha-verify", action="store_true")
    parser.add_argument("--no-console", action="store_true", help="Release user build mode: no hvc1 shell, shutdown via VM stop")
    parser.add_argument("--keep-work-disks", action="store_true")
    args = parser.parse_args()

    runtime_dir = Path(args.runtime_dir).resolve()
    image_dir = Path(args.image_dir).resolve()
    log_dir = Path(args.log_dir).resolve()
    hostctl = Path(args.hostctl).resolve()
    log_dir.mkdir(parents=True, exist_ok=True)

    # Verify Medium Integrity (non-admin)
    groups_out = subprocess.check_output(["whoami.exe", "/groups"], text=True)
    has_medium = "S-1-16-8192" in groups_out
    admin_deny = ("S-1-5-32-544" not in groups_out) or (
        "deny only" in groups_out.lower() and "S-1-5-32-544" in groups_out
    )
    if not (has_medium and admin_deny):
        raise SystemExit(f"C1 runner MUST execute at Medium Integrity (non-admin)!\n{groups_out}")
    print("TOKEN OK  Medium Integrity (S-1-16-8192, Administrators=deny-only)", flush=True)

    # Verify zero adb.exe running during C1 control-channel phase
    tasklist = subprocess.check_output(["tasklist.exe", "/FI", "IMAGENAME eq adb.exe"], text=True)
    if "adb.exe" in tasklist.lower():
        raise SystemExit(f"Found running adb.exe process before C1 acceptance:\n{tasklist}")
    print("ADB CHECK OK  0 adb.exe processes running", flush=True)

    if not args.skip_sha_verify:
        verify_sha256sums(image_dir)

    apk_path = Path(args.apk).resolve() if args.apk else (image_dir / "apks" / "WsaDexProbe.apk")
    if not apk_path.is_file():
        raise SystemExit(f"Missing C1 test APK: {apk_path}")
    if not hostctl.is_file():
        raise SystemExit(f"Missing wsa-hostctl binary: {hostctl}")

    work_disk_dir = log_dir / "work-disks"
    prepare_sparse_disks(image_dir, work_disk_dir)
    print(f"Prepared immutable sparse work disks in {work_disk_dir}", flush=True)

    session = WhpGuestSession(runtime_dir, image_dir, log_dir / "vm", "C1", disk_dir=work_disk_dir)
    results: dict[str, str] = {}
    try:
        session.start()
        pipe_path = rf"\\.\pipe\{session.host_guid}\vsock-guest-22355"
        print(f"[C1] Running wsa-hostctl c1-acceptance via {pipe_path}", flush=True)
        t0 = time.time()
        cmd = [
            str(hostctl),
            "c1-acceptance",
            "--host-guid", session.host_guid,
            "--apk", str(apk_path),
            "--package", args.package,
            "--wait-seconds", str(args.wait_seconds),
        ]
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=args.wait_seconds + 240)
        elapsed = time.time() - t0
        (log_dir / "hostctl-c1.stdout.log").write_text(proc.stdout, encoding="utf-8")
        (log_dir / "hostctl-c1.stderr.log").write_text(proc.stderr, encoding="utf-8")
        print(proc.stdout, end="", flush=True)
        if proc.stderr:
            print(proc.stderr, end="", file=sys.stderr, flush=True)

        # Re-verify zero adb.exe during C1 acceptance
        tasklist2 = subprocess.check_output(["tasklist.exe", "/FI", "IMAGENAME eq adb.exe"], text=True)
        if "adb.exe" in tasklist2.lower():
            raise RuntimeError("adb.exe appeared during C1 acceptance")

        for line in proc.stdout.splitlines():
            if "=" in line and not line.startswith("check ") and not line.startswith("note "):
                k, v = line.split("=", 1)
                results[k.strip()] = v.strip()

        results["hostctl_exit_code"] = str(proc.returncode)
        results["c1_elapsed_sec"] = f"{elapsed:.1f}"
        results["token_integrity"] = "Medium(S-1-16-8192)"
        results["adb_processes"] = "0"

        if proc.returncode != 0 or results.get("result") != "PASS" or results.get("checks_passed") != "26/26":
            raise RuntimeError(
                f"wsa-hostctl c1-acceptance failed: rc={proc.returncode}, "
                f"checks_passed={results.get('checks_passed')}, result={results.get('result')}"
            )

        # Inspect SELinux & AVC denials in guest kernel log (if userdebug console available)
        if not args.no_console:
            enforce = session.run_sh("getenforce", timeout=10.0).splitlines()[-1].strip()
            avc_bridge = session.run_sh("su 0 dmesg | grep -i 'avc: denied' | grep -i wsa_bridge || true", timeout=15.0).strip()
            results["guest_getenforce"] = enforce
            results["wsa_bridge_avc_denials"] = "0" if not avc_bridge else str(len(avc_bridge.splitlines()))
            print(f"[C1] guest getenforce={enforce} wsa_bridge_avc_denials={results['wsa_bridge_avc_denials']}", flush=True)
            if enforce != "Enforcing" or avc_bridge:
                raise RuntimeError(f"SELinux audit failed: enforce={enforce}, avc={avc_bridge}")
            rc_shut = session.clean_shutdown(timeout=60.0)
        else:
            # Release build has no debug console; terminate cleanly
            if session.proc and session.proc.poll() is None:
                session.proc.terminate()
                try:
                    rc_shut = session.proc.wait(timeout=15)
                except subprocess.TimeoutExpired:
                    session.proc.kill()
                    rc_shut = session.proc.wait(timeout=5)
            else:
                rc_shut = session.proc.returncode if session.proc else 0
            session.stop_flag = True
            if session.console:
                session.console.close()
        results["shutdown_rc"] = str(rc_shut)
    except Exception:
        session.clean_shutdown(timeout=15.0)
        raise
    finally:
        if not args.keep_work_disks and work_disk_dir.exists():
            shutil.rmtree(work_disk_dir, ignore_errors=True)

    # Also verify kernel_hvc0.log has zero wsa_bridge_app AVC denials
    klog = log_dir / "vm" / "kernel_hvc0.log"
    if klog.is_file():
        ktxt = klog.read_text(encoding="utf-8", errors="replace")
        bridge_avcs = [ln for ln in ktxt.splitlines() if "avc: denied" in ln and "wsa_bridge" in ln]
        results["kernel_log_bridge_avc_denials"] = str(len(bridge_avcs))
        if bridge_avcs:
            raise RuntimeError("Found wsa_bridge AVC denials in kernel_hvc0.log:\n" + "\n".join(bridge_avcs[:10]))

    summary_text = "\n".join(f"{k}={v}" for k, v in results.items()) + "\n"
    (log_dir / "c1-summary.txt").write_text(summary_text, encoding="utf-8")
    print("\n=== WHP C1 SUMMARY ===\n" + summary_text, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
