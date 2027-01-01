#!/usr/bin/env python3
"""Windows Medium-Integrity WHP H4 acceptance runner:
Native WinUI 3 WSA Settings Center (4 NavigationView tabs: Addons, Apps & GMS Policy,
Performance & Memory, Desktop & System), Start Menu WSA Settings.lnk, dark-theme high-DPI
RenderTargetBitmap visual captures of all 4 tabs, atomic validation gates, live control apply,
full VM restart persistence (vCPU/RAM/idle-reclaim/GMS policies), diagnostics .zip export,
and zero-residual uninstall (0 ADB, pure Windows).
"""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import whp_g2_runner as g2  # noqa: E402
import whp_h3_runner as h3  # noqa: E402


def inspect_dark_ui_png(png_path: Path) -> dict:
    info = h3.count_non_black(png_path)
    info["bytes"] = png_path.stat().st_size
    if info["width"] < 800 or info["height"] < 500:
        raise RuntimeError(f"Settings screenshot too small: {png_path} -> {info}")
    if info["non_black_ratio"] < 0.70 or info["distinct_quantized_colors"] < 12:
        raise RuntimeError(f"Settings screenshot looks blank or flat: {png_path} -> {info}")
    return info


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", required=True)
    parser.add_argument("--runtime-dir", required=True)
    parser.add_argument("--release-image-dir", required=True)
    parser.add_argument("--gms-source", required=True)
    parser.add_argument("--test-apk-dir", required=True)
    parser.add_argument("--cert-dir", required=True)
    parser.add_argument("--msix-dir", required=True)
    parser.add_argument("--log-dir", required=True)
    args = parser.parse_args()

    repo = Path(args.repo_root).resolve()
    runtime_dir = Path(args.runtime_dir).resolve()
    release_image_dir = Path(args.release_image_dir).resolve()
    gms_source = Path(args.gms_source).resolve()
    test_apk_dir = Path(args.test_apk_dir).resolve()
    cert_dir = Path(args.cert_dir).resolve()
    msix_dir = Path(args.msix_dir).resolve()
    log_dir = Path(args.log_dir).resolve()
    log_dir.mkdir(parents=True, exist_ok=True)

    g2.verify_medium_integrity_and_zero_adb()

    ctl_repo = repo / "host" / "ctl" / "bin" / "Release" / "x64" / "wsa-ctl.exe"
    daemon_repo = repo / "host" / "daemon" / "bin" / "Release" / "x64" / "wsa-daemon.exe"
    winhost_repo = repo / "host" / "window-host" / "bin" / "Release" / "x64" / "wsa-window-host.exe"
    build_msix_ps1 = repo / "tools" / "msix" / "build-wsa-msix.ps1"
    install_msix_ps1 = repo / "tools" / "msix" / "install-wsa-msix.ps1"
    uninstall_msix_ps1 = repo / "tools" / "msix" / "uninstall-wsa-msix.ps1"
    gms_probe_apk = test_apk_dir / "WsaGmsProbe.apk"

    for p in (ctl_repo, daemon_repo, winhost_repo, gms_source, gms_probe_apk):
        if not p.is_file():
            raise RuntimeError(f"Required H4 input missing: {p}")

    mf_hits = g2.check_pe_no_mf_codecs([
        daemon_repo,
        winhost_repo,
        runtime_dir / "crosvm.exe",
        runtime_dir / "gfxstream_backend.dll",
    ])
    if mf_hits:
        raise RuntimeError(f"Forbidden Media Foundation codec imports detected: {mf_hits}")

    summary: dict = {"pe_mf_codec_imports": 0}

    # 1. Offline CLI negative argument gates
    bad_cli_cases = [
        (["settings", "--tab", "bogus"], 2),
        (["config", "set"], 2),
        (["config", "bogus"], 2),
        (["diagnostics", "bogus"], 2),
    ]
    for argv, want_rc in bad_cli_cases:
        rc, _, _ = h3.run_ctl_raw(ctl_repo, argv, timeout=15.0)
        if rc != want_rc:
            raise RuntimeError(f"Expected rc={want_rc} for {argv}, got rc={rc}")
    summary["cli_negative_gates_passed"] = len(bad_cli_cases)

    # 2. Build & sideload signed slim MSIX v1.11.1.0 with updated H4 binaries
    print("[H4] Building signed slim MSIX v1.11.1.0 with WinUI 3 Settings Center...", flush=True)
    msix = h3.run_ps_json(
        build_msix_ps1,
        [
            "-Version", "1.11.1.0",
            "-RuntimeDir", str(runtime_dir),
            "-ImageDir", str(release_image_dir),
            "-CertDir", str(cert_dir),
            "-OutputDir", str(msix_dir),
        ],
        timeout=420.0,
    )
    if msix.get("debugCrtDllCount", -1) != 0 or not msix.get("osReadOnly"):
        raise RuntimeError(f"Unexpected MSIX hygiene metadata: {msix}")
    summary["msix"] = msix

    alias_ctl = Path(os.environ["LOCALAPPDATA"]) / "Microsoft" / "WindowsApps" / "wsa-ctl.exe"
    h3.run_ps_json(uninstall_msix_ps1, [], timeout=90.0)

    try:
        print("[H4] Sideloading MSIX v1.11.1.0...", flush=True)
        inst = h3.run_ps_json(install_msix_ps1, ["-MsixPath", msix["msixPath"]], timeout=120.0)
        local_state = Path(inst["localStateDir"])

        # Install optional GMS addon purely on Windows so Addons & Apps tabs show live GMS state
        print("[H4] Installing pure-Windows gms-addon.img for rich Settings Center verification...", flush=True)
        h3.run_ctl_json(
            alias_ctl,
            ["addon", "install", "gms", "--source", str(gms_source), "--addons-dir", str(local_state / "addons")],
            timeout=360.0,
        )

        # Boot WSA directly via `wsa-ctl settings --tab addons`!
        print("[H4] Booting WSA via `wsa-ctl settings --tab addons`...", flush=True)
        open_resp = h3.run_ctl_json(alias_ctl, ["settings", "--tab", "addons"], timeout=240.0)
        if not open_resp.get("settingsOpened"):
            raise RuntimeError(f"wsa-ctl settings failed: {open_resp}")

        # Install WsaGmsProbe so Apps & GMS Policy tab has both system + user GMS-detected apps
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "install-apk", str(gms_probe_apk), "--no-launch", timeout=90.0)
        time.sleep(1.5)

        # Verify Start Menu shortcut "WSA Settings.lnk" exists and targets wsa-ctl.exe settings
        start_menu_wsa = Path(os.environ["APPDATA"]) / "Microsoft" / "Windows" / "Start Menu" / "Programs" / "WSA"
        settings_lnk = start_menu_wsa / "WSA Settings.lnk"
        if not settings_lnk.is_file():
            raise RuntimeError(f"Start Menu shortcut missing: {settings_lnk}")
        summary["start_menu_settings_lnk"] = str(settings_lnk)

        # Capture crisp high-DPI dark-theme RenderTargetBitmap PNGs of ALL 4 NavigationView tabs
        tab_shots: dict = {}
        for tab in ("addons", "apps", "performance", "system"):
            shot_path = log_dir / f"h4-tab-{tab}.png"
            print(f"[H4] Capturing Settings Center tab '{tab}' -> {shot_path.name}...", flush=True)
            cap = h3.run_ctl_json(
                alias_ctl, ["settings", "--tab", tab, "--screenshot", str(shot_path)], timeout=45.0
            )
            if not cap.get("ok") or not shot_path.is_file():
                raise RuntimeError(f"Failed capturing tab '{tab}': {cap}")
            tab_shots[tab] = inspect_dark_ui_png(shot_path)
        summary["initial_tab_screenshots"] = tab_shots

        # Atomic validation gate on settings_set (valid cpus=6 paired with invalid memMb=999 must NOT mutate state)
        cfg_before = h3.run_ctl_json(alias_ctl, ["config", "get"], timeout=20.0)
        rc_bad_set, _, _ = h3.run_ctl_raw(
            alias_ctl, ["config", "set", "--cpus", "6", "--mem", "999"], timeout=20.0
        )
        cfg_after_bad = h3.run_ctl_json(alias_ctl, ["config", "get"], timeout=20.0)
        if (
            rc_bad_set == 0
            or cfg_after_bad.get("cpus") != cfg_before.get("cpus")
            or cfg_after_bad.get("memMb") != cfg_before.get("memMb")
        ):
            raise RuntimeError(
                f"Atomic settings_set rejection failed: rc={rc_bad_set}, before={cfg_before}, after={cfg_after_bad}"
            )
        rc_bad_path, _, _ = h3.run_ctl_raw(
            alias_ctl, ["config", "set", "--shared-dir", "..\\escape"], timeout=20.0
        )
        if rc_bad_path == 0:
            raise RuntimeError("Relative traversal --shared-dir was not rejected!")

        # Exercise live controls across tabs:
        # 1. Apps & GMS Policy: set org.wsa.probe.gms -> force_off
        print("[H4] Updating per-app GMS policy, VM resources, timers, window mode & diagnostics...", flush=True)
        h3.run_ctl_json(alias_ctl, ["gms", "policy", "org.wsa.probe.gms", "force_off"], timeout=20.0)
        # 2. Performance & Memory: update vCPU=6, RAM=6144, idleReclaim=45s, GMS timers=15/90s, trigger reclaim
        cfg_upd = h3.run_ctl_json(
            alias_ctl,
            ["config", "set", "--cpus", "6", "--mem", "6144", "--idle-reclaim", "45"],
            timeout=20.0,
        )
        if (
            cfg_upd.get("cpus") != 6
            or cfg_upd.get("memMb") != 6144
            or cfg_upd.get("idleReclaimSeconds") != 45
            or not cfg_upd.get("restartRequired")
        ):
            raise RuntimeError(f"Unexpected config set response: {cfg_upd}")
        h3.run_ctl_json(alias_ctl, ["gms", "config", "--freeze-delay", "15", "--disable-delay", "90"], timeout=20.0)
        rec_resp = h3.run_ctl_json(alias_ctl, ["reclaim"], timeout=60.0)
        if not rec_resp.get("ok"):
            raise RuntimeError(f"Idle reclaim failed: {rec_resp}")

        # 3. Desktop & System: switch windowMode to phone & back to tablet, rebind audio, export diagnostics .zip
        set_open = g2.call_ctl(
            alias_ctl, r"\\.\pipe\WsaDaemon", "launch", "com.android.settings", "--wait-frame", timeout=90.0
        )
        set_win = int(set_open["windowId"])
        h3.run_ctl_json(alias_ctl, ["config", "set", "--window-mode", "phone", "--apply-open"], timeout=45.0)
        st_phone = h3.run_ctl_json(alias_ctl, ["status"], timeout=15.0)
        if st_phone.get("windowMode") != "phone":
            raise RuntimeError(f"Window mode did not switch to phone: {st_phone}")
        h3.run_ctl_json(alias_ctl, ["config", "set", "--window-mode", "tablet", "--apply-open"], timeout=45.0)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(set_win))

        aud_reb = h3.run_ctl_json(alias_ctl, ["audio", "rebind"], timeout=20.0)
        if not aud_reb.get("ok"):
            raise RuntimeError(f"Audio rebind failed: {aud_reb}")

        diag_zip = log_dir / "h4-diagnostics-export.zip"
        if diag_zip.exists():
            diag_zip.unlink()
        rc_bad_zip, _, _ = h3.run_ctl_raw(
            alias_ctl, ["diagnostics", "export", str(log_dir / "bad.txt")], timeout=20.0
        )
        if rc_bad_zip == 0:
            raise RuntimeError("Non-.zip diagnostics export path was not rejected!")

        diag_resp = h3.run_ctl_json(alias_ctl, ["diagnostics", "export", str(diag_zip)], timeout=45.0)
        if not diag_resp.get("ok") or not diag_zip.is_file():
            raise RuntimeError(f"Diagnostics export failed: {diag_resp}")

        # Verify relative CWD paths work cleanly in packaged MSIX mode (resolved against caller CWD)
        rel_diag_name = "h4-rel-diag.zip"
        rel_shot_name = "h4-rel-system.png"
        for rel_p in (log_dir / rel_diag_name, log_dir / rel_shot_name):
            if rel_p.exists():
                rel_p.unlink()
        p_rel_diag = subprocess.run(
            [str(alias_ctl), "diagnostics", "export", rel_diag_name],
            cwd=str(log_dir),
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            timeout=45.0,
        )
        p_rel_shot = subprocess.run(
            [str(alias_ctl), "settings", "--tab", "system", "--screenshot", rel_shot_name],
            cwd=str(log_dir),
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            timeout=45.0,
        )
        if (
            p_rel_diag.returncode != 0
            or not (log_dir / rel_diag_name).is_file()
            or p_rel_shot.returncode != 0
            or not (log_dir / rel_shot_name).is_file()
        ):
            raise RuntimeError(
                f"Relative CWD output path regression failed: diag_rc={p_rel_diag.returncode} "
                f"shot_rc={p_rel_shot.returncode}"
            )
        summary["relative_cwd_paths_ok"] = True
        with zipfile.ZipFile(diag_zip, "r") as zf:
            bad_member = zf.testzip()
            if bad_member is not None:
                raise RuntimeError(f"Corrupt member in diagnostics zip: {bad_member}")
            names = zf.namelist()
            for req_name in ("status.json", "settings.json", "addons.json", "mem.json", "net.json", "audio.json", "gms.json"):
                if req_name not in names:
                    raise RuntimeError(f"Missing {req_name} in diagnostics zip: {names}")
            for nm in names:
                low = nm.lower()
                for secret_tok in (".pfx", ".cer", ".pk8", ".pem", "userdata"):
                    if secret_tok in low:
                        raise RuntimeError(f"Forbidden sensitive artifact in diagnostics zip: {nm}")
        summary["diagnostics_zip"] = {
            "path": str(diag_zip),
            "bytes": diag_zip.stat().st_size,
            "entry_count": len(names),
            "entries": names,
        }

        # Capture updated Performance tab screenshot showing pending restart badge + updated metrics
        perf_upd_shot = log_dir / "h4-tab-performance-updated.png"
        h3.run_ctl_json(
            alias_ctl, ["settings", "--tab", "performance", "--screenshot", str(perf_upd_shot)], timeout=45.0
        )
        summary["updated_performance_screenshot"] = inspect_dark_ui_png(perf_upd_shot)

        # Close Settings Center cleanly & verify full daemon restart applies persisted CPU/RAM/timers/policies!
        h3.run_ctl_json(alias_ctl, ["settings", "--close"], timeout=15.0)
        print("[H4] Shutting down WSA & restarting to verify persisted settings (6 vCPU / 6144 MiB)...", flush=True)
        h3.run_ctl_json(alias_ctl, ["shutdown"], timeout=60.0)
        deadline = time.time() + 45.0
        while time.time() < deadline:
            tl = subprocess.check_output(["tasklist.exe", "/FI", "IMAGENAME eq wsa-daemon.exe"], text=True)
            if "wsa-daemon.exe" not in tl.lower():
                break
            time.sleep(0.5)

        # Relaunch WSA via `wsa-ctl settings --tab performance` -> must boot with 6 vCPU / 6144 MiB / 45s idle!
        h3.run_ctl_json(alias_ctl, ["settings", "--tab", "performance"], timeout=240.0)
        cfg_restarted = h3.run_ctl_json(alias_ctl, ["config", "get"], timeout=20.0)
        gms_restarted = h3.run_ctl_json(alias_ctl, ["gms", "status"], timeout=20.0)
        if (
            cfg_restarted.get("activeCpus") != 6
            or cfg_restarted.get("activeMemMb") != 6144
            or cfg_restarted.get("idleReclaimSeconds") != 45
            or cfg_restarted.get("restartRequired") is not False
            or gms_restarted.get("stage1FreezeDelaySec") != 15
            or gms_restarted.get("stage2DisableDelaySec") != 90
            or gms_restarted.get("policies", {}).get("org.wsa.probe.gms") != "force_off"
        ):
            raise RuntimeError(
                f"Settings did not persist/apply across restart: cfg={cfg_restarted}, gms={gms_restarted}"
            )
        summary["restart_persistence"] = {
            "active_cpus": cfg_restarted.get("activeCpus"),
            "active_mem_mb": cfg_restarted.get("activeMemMb"),
            "idle_reclaim_sec": cfg_restarted.get("idleReclaimSeconds"),
            "restart_required": cfg_restarted.get("restartRequired"),
            "gms_stage1_sec": gms_restarted.get("stage1FreezeDelaySec"),
            "gms_stage2_sec": gms_restarted.get("stage2DisableDelaySec"),
            "probe_policy": gms_restarted.get("policies", {}).get("org.wsa.probe.gms"),
        }
        h3.run_ctl_json(alias_ctl, ["settings", "--close"], timeout=15.0)

    finally:
        print("[H4] Uninstalling MSIX & auditing zero residual...", flush=True)
        uninst = h3.run_ps_json(uninstall_msix_ps1, [], timeout=90.0)
        summary["uninstall_cleanup"] = uninst
        if not uninst.get("ok") or not uninst.get("localStateCleaned"):
            raise RuntimeError(f"MSIX uninstall left residual state: {uninst}")

    time.sleep(1.0)
    g2.verify_medium_integrity_and_zero_adb()
    lingering: dict[str, int] = {}
    for exe_name in ("adb.exe", "crosvm.exe", "wsa-daemon.exe", "wsa-window-host.exe"):
        tl = subprocess.check_output(["tasklist.exe", "/FI", f"IMAGENAME eq {exe_name}"], text=True)
        lingering[exe_name] = sum(1 for ln in tl.splitlines() if ln.lower().startswith(exe_name.lower()))
    summary["lingering_processes"] = lingering
    if any(v != 0 for v in lingering.values()):
        raise RuntimeError(f"Lingering WSA/ADB processes after H4: {lingering}")

    summary["result"] = "PASS"
    (log_dir / "h4-summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print("WHP H4 ACCEPTANCE PASSED:", json.dumps(summary), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
