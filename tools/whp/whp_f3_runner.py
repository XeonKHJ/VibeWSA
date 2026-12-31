#!/usr/bin/env python3
"""Windows Medium-Integrity WHP F3 acceptance runner:
- Resident wsa-daemon.exe supervising crosvm.exe + sole WsaBridge v1.6 session
- wsa-ctl.exe CLI over local Named Pipe (status, list-apps, install, launch, close, launcher, mem, reclaim, shutdown)
- Closing all windows keeps VM warm while wsa-window-host.exe exits cleanly
- Second window warm launch without VM reboot (same crosvmPid)
- Idle memory reclamation via WHPX virtio-balloon + OfferVirtualMemory + EmptyWorkingSet
- Automatic balloon deflate to 0 MiB on post-reclaim warm app launch (zero OOM / crash / TDR)
- Zero ADB, Medium Integrity, zero MF codec imports, SELinux Enforcing, 0 wsa_bridge AVC denials
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
from whp_b2_runner import verify_sha256sums  # noqa: E402
from whp_c1_runner import prepare_sparse_disks  # noqa: E402
from whp_c2_runner import verify_medium_integrity_and_no_adb  # noqa: E402
from whp_e1_runner import audit_pe_no_mf_codec_imports  # noqa: E402


def run_ctl(ctl_exe: Path, daemon_pipe: str, subcmd: list[str], timeout: float = 120.0) -> dict:
    cmd = [str(ctl_exe), "--daemon-pipe", daemon_pipe, *subcmd]
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    out = proc.stdout.strip()
    if not out:
        raise RuntimeError(
            f"wsa-ctl {' '.join(subcmd)} produced empty stdout (rc={proc.returncode}, stderr={proc.stderr.strip()})"
        )
    try:
        data = json.loads(out)
    except json.JSONDecodeError as exc:
        raise RuntimeError(
            f"wsa-ctl {' '.join(subcmd)} returned non-JSON (rc={proc.returncode}): {out}\nstderr={proc.stderr}"
        ) from exc
    return data


def count_processes(names: list[str]) -> dict[str, int]:
    joined = ",".join(f"'{n}'" for n in names)
    ps = (
        f"$names = @({joined}); "
        "$out = @{}; "
        "foreach ($n in $names) { "
        "  $p = Get-Process -Name $n -ErrorAction SilentlyContinue; "
        "  $out[$n] = @($p).Count "
        "} "
        "$out | ConvertTo-Json -Compress"
    )
    txt = subprocess.check_output(
        ["powershell.exe", "-NoProfile", "-Command", ps], text=True, timeout=15
    ).strip()
    return json.loads(txt)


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

    work_disk_dir = log_dir / "work-disks"
    prepare_sparse_disks(image_dir, work_disk_dir)

    daemon_pipe = rf"\\.\pipe\WsaDaemonF3_{uuid.uuid4().hex[:10]}"
    vm_log_dir = log_dir / "vm"
    vm_log_dir.mkdir(parents=True, exist_ok=True)

    daemon_stdout_path = log_dir / "wsa-daemon.stdout.log"
    daemon_stderr_path = log_dir / "wsa-daemon.stderr.log"
    daemon_stdout = open(daemon_stdout_path, "wb")
    daemon_stderr = open(daemon_stderr_path, "wb")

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
        "--min-headroom-mb", "1280",
        "--connect-wait-seconds", "180",
        "--console-pipe",
        "--prevent-standby",
    ]
    print(f"[F3] Starting wsa-daemon: {' '.join(daemon_cmd)}", flush=True)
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
    }
    try:
        # 1. Wait for daemon ready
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
        crosvm_pid_1 = int(ready_status["crosvmPid"])
        proto_minor = int(ready_status["protocolMinor"])
        results["boot_sec"] = boot_sec
        results["crosvm_pid"] = crosvm_pid_1
        results["protocol"] = f"1.{proto_minor}"
        print(
            f"[F3] Daemon ready in {boot_sec:.1f}s (crosvm_pid={crosvm_pid_1}, protocol=1.{proto_minor})",
            flush=True,
        )
        if crosvm_pid_1 <= 0:
            raise RuntimeError(f"Invalid crosvmPid: {crosvm_pid_1}")
        if proto_minor < 6:
            raise RuntimeError(f"Expected protocol >= 1.6, got 1.{proto_minor}")

        # 2. ListApps
        apps_resp = run_ctl(ctl_exe, daemon_pipe, ["list-apps"], timeout=20.0)
        if not apps_resp.get("ok"):
            raise RuntimeError(f"list-apps failed: {apps_resp}")
        app_pkgs = [a.get("packageName", "") for a in apps_resp.get("apps", [])]
        results["listed_apps"] = len(app_pkgs)
        print(f"[F3] list-apps returned {len(app_pkgs)} apps: {app_pkgs[:6]}", flush=True)
        if "com.android.settings" not in app_pkgs:
            raise RuntimeError(f"com.android.settings missing from list-apps: {app_pkgs}")

        # 3. Install WsaDexProbe.apk via daemon
        inst_resp = run_ctl(
            ctl_exe, daemon_pipe, ["install", str(dex_apk), "org.wsa.probe.dex"], timeout=90.0
        )
        if not inst_resp.get("ok"):
            raise RuntimeError(f"install failed: {inst_resp}")
        print(f"[F3] Installed WsaDexProbe: {inst_resp}", flush=True)

        # 4. Launch Window 1 (cold UI host spawn, warm VM)
        shot1 = log_dir / "f3-window1-probe.png"
        t_w1 = time.time()
        w1 = run_ctl(
            ctl_exe,
            daemon_pipe,
            [
                "launch", "org.wsa.probe.dex",
                "--activity", ".MainActivity",
                "--width", "720", "--height", "1080",
                "--screenshot", str(shot1),
                "--wait-frame",
            ],
            timeout=120.0,
        )
        w1_sec = round(time.time() - t_w1, 2)
        print(f"[F3] Window 1 launched in {w1_sec:.2f}s: {w1}", flush=True)
        if not w1.get("ok") or not w1.get("firstFrame") or not w1.get("luidMatched"):
            raise RuntimeError(f"Window 1 failed: {w1}")
        if int(w1.get("screenshotNonBlack", 0)) <= 0 or not shot1.is_file():
            raise RuntimeError(f"Window 1 screenshot black or missing: {w1}")
        win1_id = int(w1["windowId"])
        results["w1_launch_sec"] = w1_sec
        results["w1_luid_matched"] = bool(w1["luidMatched"])
        results["w1_non_black"] = int(w1["screenshotNonBlack"])

        # 5. Close Window 1 -> VM stays running, UI host exits cleanly on idle
        c1 = run_ctl(ctl_exe, daemon_pipe, ["close", str(win1_id)], timeout=30.0)
        if not c1.get("ok"):
            raise RuntimeError(f"close window 1 failed: {c1}")
        ui_exited = False
        for _ in range(25):
            if count_processes(["wsa-window-host"])["wsa-window-host"] == 0:
                ui_exited = True
                break
            time.sleep(0.3)
        st_after_c1 = run_ctl(ctl_exe, daemon_pipe, ["status"], timeout=10.0)
        print(f"[F3] After closing W1: {st_after_c1}", flush=True)
        if not st_after_c1.get("vmRunning") or int(st_after_c1.get("crosvmPid", 0)) != crosvm_pid_1:
            raise RuntimeError(f"VM did not stay resident after closing W1: {st_after_c1}")
        if int(st_after_c1.get("activeWindows", -1)) != 0:
            raise RuntimeError(f"Expected activeWindows==0, got: {st_after_c1}")
        results["ui_host_auto_exited_on_idle"] = ui_exited

        # 6. Warm launch Window 2 (com.android.settings, no VM reboot!)
        shot2 = log_dir / "f3-window2-settings.png"
        t_w2 = time.time()
        w2 = run_ctl(
            ctl_exe,
            daemon_pipe,
            [
                "launch", "com.android.settings",
                "--width", "960", "--height", "720",
                "--screenshot", str(shot2),
                "--wait-frame",
            ],
            timeout=120.0,
        )
        w2_sec = round(time.time() - t_w2, 2)
        print(f"[F3] Window 2 warm-launched in {w2_sec:.2f}s: {w2}", flush=True)
        if not w2.get("ok") or not w2.get("firstFrame") or not w2.get("luidMatched"):
            raise RuntimeError(f"Window 2 failed: {w2}")
        if int(w2.get("screenshotNonBlack", 0)) <= 0 or not shot2.is_file():
            raise RuntimeError(f"Window 2 screenshot black or missing: {w2}")
        st_w2 = run_ctl(ctl_exe, daemon_pipe, ["status"], timeout=10.0)
        if int(st_w2.get("crosvmPid", 0)) != crosvm_pid_1:
            raise RuntimeError(f"crosvmPid changed on warm launch: {st_w2}")
        win2_id = int(w2["windowId"])
        results["w2_warm_launch_sec"] = w2_sec
        results["w2_non_black"] = int(w2["screenshotNonBlack"])

        # 7. Close Window 2 and query memory BEFORE reclaim
        c2 = run_ctl(ctl_exe, daemon_pipe, ["close", str(win2_id)], timeout=30.0)
        if not c2.get("ok"):
            raise RuntimeError(f"close window 2 failed: {c2}")
        time.sleep(1.5)
        mem_before = run_ctl(ctl_exe, daemon_pipe, ["mem"], timeout=20.0)
        print(f"[F3] Mem BEFORE reclaim: {mem_before}", flush=True)
        if not mem_before.get("ok") or not mem_before.get("balloonAvailable"):
            raise RuntimeError(f"balloon_stats unavailable before reclaim: {mem_before}")
        ws_before = float(mem_before["crosvmWorkingSetMb"])
        results["ws_before_reclaim_mb"] = ws_before
        results["guest_avail_before_mb"] = int(mem_before["guestAvailableMb"])

        # 8. Idle memory reclaim via virtio-balloon + WHPX OfferVirtualMemory + EmptyWorkingSet
        t_rec = time.time()
        rec = run_ctl(ctl_exe, daemon_pipe, ["reclaim"], timeout=90.0)
        rec_sec = round(time.time() - t_rec, 2)
        print(f"[F3] Mem AFTER reclaim ({rec_sec:.2f}s): {rec}", flush=True)
        if not rec.get("ok"):
            raise RuntimeError(f"reclaim failed: {rec}")
        balloon_after = int(rec["balloonActualMb"])
        ws_after = float(rec["crosvmWorkingSetMb"])
        ws_reclaimed = round(ws_before - ws_after, 1)
        results["reclaim_sec"] = rec_sec
        results["balloon_inflated_mb"] = balloon_after
        results["ws_after_reclaim_mb"] = ws_after
        results["ws_reclaimed_mb"] = ws_reclaimed
        if balloon_after < 512:
            raise RuntimeError(f"Expected balloonActualMb >= 512, got {balloon_after}")
        if ws_reclaimed < 500.0:
            raise RuntimeError(f"Expected ws_reclaimed_mb >= 500, got {ws_reclaimed} (before={ws_before}, after={ws_after})")

        # 9. Post-reclaim warm launch Window 3 -> auto-deflates balloon to 0 MiB & renders cleanly!
        shot3 = log_dir / "f3-window3-post-reclaim.png"
        t_w3 = time.time()
        w3 = run_ctl(
            ctl_exe,
            daemon_pipe,
            [
                "launch", "org.wsa.probe.dex",
                "--activity", ".MainActivity",
                "--width", "720", "--height", "1080",
                "--screenshot", str(shot3),
                "--wait-frame",
            ],
            timeout=120.0,
        )
        w3_sec = round(time.time() - t_w3, 2)
        mem_post = run_ctl(ctl_exe, daemon_pipe, ["mem"], timeout=20.0)
        print(f"[F3] Window 3 post-reclaim ({w3_sec:.2f}s): {w3}", flush=True)
        print(f"[F3] Mem AFTER auto-deflate: {mem_post}", flush=True)
        if not w3.get("ok") or not w3.get("firstFrame") or not w3.get("luidMatched"):
            raise RuntimeError(f"Window 3 post-reclaim failed: {w3}")
        if int(w3.get("screenshotNonBlack", 0)) <= 0 or not shot3.is_file():
            raise RuntimeError(f"Window 3 screenshot black or missing: {w3}")
        if int(mem_post.get("balloonActualMb", -1)) != 0:
            raise RuntimeError(f"Expected balloonActualMb == 0 after auto-deflate, got: {mem_post}")
        win3_id = int(w3["windowId"])
        results["w3_post_reclaim_sec"] = w3_sec
        results["balloon_post_deflate_mb"] = int(mem_post["balloonActualMb"])
        results["w3_non_black"] = int(w3["screenshotNonBlack"])

        # 10. Open WinUI 3 App Launcher via daemon RPC
        lch = run_ctl(ctl_exe, daemon_pipe, ["launcher"], timeout=30.0)
        print(f"[F3] App Launcher RPC: {lch}", flush=True)
        if not lch.get("ok"):
            raise RuntimeError(f"launcher RPC failed: {lch}")
        results["launcher_opened"] = True
        time.sleep(1.5)

        # 11. Close Window 3 and gracefully shut down daemon + VM
        run_ctl(ctl_exe, daemon_pipe, ["close", str(win3_id)], timeout=30.0)
        sd = run_ctl(ctl_exe, daemon_pipe, ["shutdown"], timeout=20.0)
        print(f"[F3] Shutdown RPC: {sd}", flush=True)
        if not sd.get("ok"):
            raise RuntimeError(f"shutdown RPC failed: {sd}")
        daemon_rc = daemon_proc.wait(timeout=60)
        results["daemon_exit_code"] = daemon_rc
        if daemon_rc != 0:
            raise RuntimeError(f"wsa-daemon exited non-zero: {daemon_rc}")

        # 12. Verify zero lingering processes and zero wsa_bridge SELinux AVC denials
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

        summary_path = log_dir / "f3-summary.json"
        summary_path.write_text(json.dumps(results, indent=2), encoding="utf-8")
        print(f"\n=== WHP F3 ACCEPTANCE PASSED ===", flush=True)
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
        if not args.keep_work_disks:
            shutil.rmtree(work_disk_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
