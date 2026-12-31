#!/usr/bin/env python3
r"""
WHP Phase G5 Acceptance Runner (Medium Integrity, 0 ADB, Lock-Screen Safe):
1. WHP Preflight Check (`WHvGetCapability(HypervisorPresent)`) + Simulated WHP-Missing WinUI 3 Setup Guide UI
   (rendered via Direct2D/XAML RenderTargetBitmap -> PNG, lock-screen safe).
2. Certificate & Output Repo-Boundary Guards (private keys & MSIX archives strictly rejected inside Git repo).
3. Reproducible MSIX Packaging & SHA-256 Authenticode Signing (`WsaWhp_1.10.0.0_x64.msix` & `WsaWhp_1.10.1.0_x64.msix`)
   using 100% read-only `os.img` (`build_type=user`, `os_readonly=1`, `0` `adb.exe`).
4. Medium-Integrity MSIX Sideload Install (`v1.10.0.0`), AppExecutionAlias (`wsa-ctl.exe`), Direct Read-Only `os.img`
   Mounting from `C:\Program Files\WindowsApps\<PackageFullName>\images\os.img` (ZERO 2.6 GiB `os.img` copy in `LocalState`),
   2-pane Tablet Settings zero-copy render, and `WsaDexProbe.apk` install (`AMBER` run=1 + Start Menu `.lnk`).
5. Medium-Integrity In-Place MSIX Upgrade (`v1.10.0.0 -> v1.10.1.0`), verifying `%LOCALAPPDATA%\Packages\<PFN>\LocalState\disks\userdata.img`
   & Start Menu `.lnk` shortcut survive upgrade seamlessly and `WsaDexProbe` transitions `AMBER -> GREEN` (`run=2`)!
6. Clean MSIX Uninstall (`Remove-AppxPackage`), Start Menu cleanup, `LocalState` cleanup, and 0 lingering WSA/ADB processes.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from whp_d1_runner import detect_d1_marker  # noqa: E402
import whp_g2_runner as g2  # noqa: E402
import whp_g3b_runner as g3b  # noqa: E402


def run_ps_json(script_path: Path, extra_args: list[str], timeout: float = 300.0) -> dict:
    cmd = [
        "powershell.exe",
        "-NoProfile",
        "-ExecutionPolicy",
        "Bypass",
        "-File",
        str(script_path),
        *extra_args,
    ]
    proc = subprocess.run(
        cmd,
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"{script_path.name} failed (rc={proc.returncode}):\nstdout={proc.stdout}\nstderr={proc.stderr}"
        )
    lines = [ln.strip() for ln in proc.stdout.splitlines() if ln.strip().startswith("{")]
    if not lines:
        raise RuntimeError(f"{script_path.name} did not emit JSON:\n{proc.stdout}")
    return json.loads(lines[-1])


def count_non_black(png_path: Path) -> dict:
    w, h, rows = g3b.decode_png_rgba_rows(png_path)
    bpp = len(rows[0]) // w
    total = 0
    non_black = 0
    for y in range(0, h, 2):
        row = rows[y]
        for x in range(0, w, 2):
            off = x * bpp
            if row[off] > 8 or row[off + 1] > 8 or row[off + 2] > 8:
                non_black += 1
            total += 1
    return {"width": w, "height": h, "non_black_ratio": round(non_black / max(1, total), 4)}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo-root", required=True)
    ap.add_argument("--runtime-dir", required=True)
    ap.add_argument("--release-image-dir", required=True)
    ap.add_argument("--test-apk-dir", required=True)
    ap.add_argument("--cert-dir", required=True)
    ap.add_argument("--msix-dir", required=True)
    ap.add_argument("--log-dir", required=True)
    args = ap.parse_args()

    repo_root = Path(args.repo_root).resolve()
    runtime_dir = Path(args.runtime_dir).resolve()
    release_img_dir = Path(args.release_image_dir).resolve()
    test_apk_dir = Path(args.test_apk_dir).resolve()
    cert_dir = Path(args.cert_dir).resolve()
    msix_dir = Path(args.msix_dir).resolve()
    log_dir = Path(args.log_dir).resolve()

    g2.verify_medium_integrity_and_zero_adb()

    if log_dir.exists():
        shutil.rmtree(log_dir, ignore_errors=True)
    log_dir.mkdir(parents=True, exist_ok=True)
    msix_dir.mkdir(parents=True, exist_ok=True)

    repo_ctl = repo_root / r"host\ctl\bin\Release\x64\wsa-ctl.exe"
    repo_win_host = repo_root / r"host\window-host\bin\Release\x64\wsa-window-host.exe"
    repo_daemon = repo_root / r"host\daemon\bin\Release\x64\wsa-daemon.exe"
    new_cert_ps1 = repo_root / r"tools\msix\new-wsa-dev-cert.ps1"
    build_msix_ps1 = repo_root / r"tools\msix\build-wsa-msix.ps1"
    install_msix_ps1 = repo_root / r"tools\msix\install-wsa-msix.ps1"
    uninstall_msix_ps1 = repo_root / r"tools\msix\uninstall-wsa-msix.ps1"
    dex_apk = test_apk_dir / "WsaDexProbe.apk"

    mf_hits = g2.check_pe_no_mf_codecs(
        [runtime_dir / "crosvm.exe", runtime_dir / "gfxstream_backend.dll", repo_daemon, repo_ctl, repo_win_host]
    )
    if mf_hits != 0:
        raise SystemExit(f"Forbidden Media Foundation codec PE imports: {mf_hits}")

    summary: dict = {"pe_mf_codec_imports": mf_hits}

    # Ensure clean pre-state (shut down any default daemon & remove any stale MSIX test installation)
    run_ps_json(uninstall_msix_ps1, ["-KeepStartMenuShortcuts"], timeout=60.0)

    # 1. WHP Preflight CLI (real & simulated missing) + WinUI 3 WHP Setup Guide UI Screenshot
    print("[G5] Testing WHP HypervisorPlatform preflight CLI & WinUI 3 Setup Guide UI...", flush=True)
    pf_ok_r = subprocess.run(
        [str(repo_ctl), "preflight"], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=15.0
    )
    pf_ok = json.loads(pf_ok_r.stdout.strip())
    if pf_ok_r.returncode != 0 or not pf_ok.get("hypervisorPresent") or pf_ok.get("packaged"):
        raise RuntimeError(f"Unexpected real WHP preflight output (rc={pf_ok_r.returncode}): {pf_ok}")

    pf_sim_r = subprocess.run(
        [str(repo_ctl), "preflight", "--simulate-whp-missing"],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        timeout=15.0,
    )
    pf_sim = json.loads(pf_sim_r.stdout.strip())
    if (
        pf_sim_r.returncode != 3
        or pf_sim.get("hypervisorPresent")
        or not pf_sim.get("simulatedMissing")
        or "HypervisorPlatform" not in pf_sim.get("enableCommand", "")
    ):
        raise RuntimeError(f"Unexpected simulated-missing WHP preflight output (rc={pf_sim_r.returncode}): {pf_sim}")

    guide_shot = log_dir / "g5-whp-missing-guide.png"
    guide_r = subprocess.run(
        [
            str(repo_win_host),
            "--simulate-whp-missing",
            "--whp-guide-screenshot",
            str(guide_shot),
            "--auto-close-ms",
            "1600",
        ],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        timeout=30.0,
    )
    if guide_r.returncode != 0 or not guide_shot.is_file():
        raise RuntimeError(
            f"WinUI 3 WHP Setup Guide UI test failed (rc={guide_r.returncode}):\n{guide_r.stdout}\n{guide_r.stderr}"
        )
    guide_px = count_non_black(guide_shot)
    if guide_px["non_black_ratio"] < 0.90:
        raise RuntimeError(f"WHP Setup Guide UI screenshot looks blank: {guide_px}")
    summary["whp_preflight"] = {
        "real_hypervisor_present": True,
        "simulated_missing_rc": pf_sim_r.returncode,
        "guide_ui_screenshot": guide_px,
    }

    # 2. Repo-Boundary Negative Checks (never allow certs/keys or MSIX inside Git repo)
    bad_cert = subprocess.run(
        [
            "powershell.exe",
            "-NoProfile",
            "-ExecutionPolicy",
            "Bypass",
            "-File",
            str(new_cert_ps1),
            "-CertDir",
            str(repo_root / "tmp-forbidden-certs"),
        ],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        timeout=20.0,
    )
    if bad_cert.returncode == 0:
        raise RuntimeError("new-wsa-dev-cert.ps1 failed to reject CertDir inside Git repository!")

    # 3. Build Signed MSIX v1.10.0.0 and Upgrade MSIX v1.10.1.0 (Medium Integrity, strict Appx schema validation)
    print("[G5] Building & Authenticode-signing MSIX v1.10.0.0 and v1.10.1.0...", flush=True)
    msix_v1 = run_ps_json(
        build_msix_ps1,
        [
            "-Version",
            "1.10.0.0",
            "-RuntimeDir",
            str(runtime_dir),
            "-ImageDir",
            str(release_img_dir),
            "-OutputDir",
            str(msix_dir),
            "-CertDir",
            str(cert_dir),
        ],
        timeout=240.0,
    )
    msix_v2 = run_ps_json(
        build_msix_ps1,
        [
            "-Version",
            "1.10.1.0",
            "-RuntimeDir",
            str(runtime_dir),
            "-ImageDir",
            str(release_img_dir),
            "-OutputDir",
            str(msix_dir),
            "-CertDir",
            str(cert_dir),
        ],
        timeout=240.0,
    )
    if msix_v1.get("signatureStatus") != "Valid" or msix_v2.get("signatureStatus") != "Valid":
        raise RuntimeError(f"MSIX Authenticode signature invalid: v1={msix_v1}, v2={msix_v2}")
    if msix_v1.get("imageBuildType") != "user" or not msix_v1.get("osReadOnly"):
        raise RuntimeError(f"MSIX v1 image metadata check failed: {msix_v1}")
    summary["msix_packages"] = {"v1_10_0_0": msix_v1, "v1_10_1_0": msix_v2}

    msix_v2_path = Path(msix_v2["msixPath"])
    try:
        # 4. Sideload Install MSIX v1.10.0.0 under Medium Integrity & Boot from Read-Only WindowsApps
        print("[G5] Sideloading MSIX v1.10.0.0 under Medium Integrity...", flush=True)
        inst_v1 = run_ps_json(install_msix_ps1, ["-MsixPath", msix_v1["msixPath"]], timeout=120.0)
        if inst_v1.get("version") != "1.10.0.0":
            raise RuntimeError(f"Unexpected installed MSIX v1 version: {inst_v1}")

        alias_ctl = Path(os.environ["LOCALAPPDATA"]) / r"Microsoft\WindowsApps\wsa-ctl.exe"
        alias_wh = Path(os.environ["LOCALAPPDATA"]) / r"Microsoft\WindowsApps\wsa-window-host.exe"
        if not alias_ctl.exists() or not alias_wh.exists():
            raise RuntimeError(f"MSIX AppExecutionAlias not registered: {alias_ctl} / {alias_wh}")

        # Verify AppExecutionAlias runs with MSIX Package Identity!
        pf_pkg_r = subprocess.run(
            [str(alias_ctl), "preflight"], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=20.0
        )
        pf_pkg = json.loads(pf_pkg_r.stdout.strip())
        print("[G5] Packaged preflight via AppExecutionAlias:", json.dumps(pf_pkg), flush=True)
        if not pf_pkg.get("packaged") or not str(pf_pkg.get("packageFullName", "")).startswith(
            "Org.Wsa.Whp.Subsystem_1.10.0.0_x64__"
        ):
            raise RuntimeError(f"AppExecutionAlias wsa-ctl.exe did not run with v1.10.0.0 MSIX identity: {pf_pkg}")

        # Launch packaged Settings via AppExecutionAlias (auto-spawns packaged wsa-daemon.exe --tray,
        # mounts WindowsApps\...\images\os.img with ro=true, initializes sparse LocalState\disks\userdata.img)
        print("[G5] Launching Android Settings from packaged MSIX v1.10.0.0 (WindowsApps ro=true os.img)...", flush=True)
        t_boot = time.perf_counter()
        set_open = g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "launch", "com.android.settings", "--wait-frame", timeout=180.0)
        cold_launch_s = time.perf_counter() - t_boot
        set_win_id = int(set_open["windowId"])

        st_v1 = g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "status", timeout=15.0)
        print("[G5] Packaged daemon status (v1.10.0.0):", json.dumps(st_v1), flush=True)
        install_loc_v1 = Path(inst_v1["installLocation"]).resolve()
        local_state = Path(inst_v1["localStateDir"]).resolve()
        os_img_active = Path(st_v1["osImgPath"]).resolve()
        udata_active = Path(st_v1["userdataImgPath"]).resolve()
        if (
            not st_v1.get("packaged")
            or not st_v1.get("osReadOnly")
            or os_img_active != (install_loc_v1 / "images" / "os.img").resolve()
            or udata_active != (local_state / "disks" / "userdata.img").resolve()
            or (local_state / "disks" / "os.img").exists()
        ):
            raise RuntimeError(
                f"Read-only WindowsApps os.img separation violated! status={st_v1}, "
                f"localState_os_exists={(local_state / 'disks' / 'os.img').exists()}"
            )

        time.sleep(0.8)
        shot_settings = log_dir / "g5-msix-v1.10.0-settings.png"
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "screenshot", str(set_win_id), str(shot_settings))
        settings_px = count_non_black(shot_settings)
        if settings_px["non_black_ratio"] < 0.90:
            raise RuntimeError(f"Packaged Settings screenshot failed visual check: {settings_px}")
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(set_win_id))

        # Install WsaDexProbe.apk via packaged install-apk -> run=1 (AMBER marker) + version-stable Start Menu .lnk
        inst_dex = g2.call_ctl(
            alias_ctl, r"\\.\pipe\WsaDaemon", "install-apk", str(dex_apk), "--no-launch", timeout=90.0
        )
        dex_lnk = Path(inst_dex["shortcutPath"])
        if not dex_lnk.is_file():
            raise RuntimeError(f"Packaged install-apk did not create Start Menu .lnk: {inst_dex}")

        dex1_open = g2.call_ctl(
            alias_ctl,
            r"\\.\pipe\WsaDaemon",
            "launch",
            "org.wsa.probe.dex",
            "--width",
            "720",
            "--height",
            "1080",
            "--density",
            "320",
            "--wait-frame",
            timeout=60.0,
        )
        dex1_win = int(dex1_open["windowId"])
        time.sleep(4.0)
        shot_dex1 = log_dir / "g5-msix-v1.10.0-dex-run1.png"
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "screenshot", str(dex1_win), str(shot_dex1))
        marker1 = detect_d1_marker(shot_dex1)
        if marker1 != "AMBER":
            raise RuntimeError(f"Expected AMBER (run=1) on MSIX v1.10.0.0 first launch, got {marker1}")
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(dex1_win))

        summary["v1_install_and_run"] = {
            "cold_boot_and_launch_sec": round(cold_launch_s, 2),
            "install_location": str(install_loc_v1),
            "local_state_dir": str(local_state),
            "os_img_mounted_readonly_from_windowsapps": True,
            "local_state_os_img_duplicated": False,
            "settings_screenshot": settings_px,
            "dex_run1_marker": marker1,
            "dex_shortcut": str(dex_lnk),
        }

        # 5. In-Place Upgrade MSIX v1.10.0.0 -> v1.10.1.0 under Medium Integrity (Preserving LocalState userdata!)
        print("[G5] Upgrading MSIX in-place v1.10.0.0 -> v1.10.1.0 under Medium Integrity...", flush=True)
        inst_v2 = run_ps_json(install_msix_ps1, ["-MsixPath", msix_v2["msixPath"]], timeout=120.0)
        print("[G5] Upgrade result:", json.dumps(inst_v2), flush=True)
        if (
            not inst_v2.get("upgraded")
            or inst_v2.get("previousVersion") != "1.10.0.0"
            or inst_v2.get("version") != "1.10.1.0"
            or not inst_v2.get("userdataPreservedOnDisk")
        ):
            raise RuntimeError(f"MSIX in-place upgrade failed preservation checks: {inst_v2}")

        # Verify Start Menu .lnk created in v1.10.0.0 targets stable AppExecutionAlias (not deleted v1.10.0.0 dir!)
        lnk_target = subprocess.check_output(
            [
                "powershell.exe",
                "-NoProfile",
                "-Command",
                f"(New-Object -ComObject WScript.Shell).CreateShortcut('{str(dex_lnk)}').TargetPath",
            ],
            stdin=subprocess.DEVNULL,
            text=True,
            timeout=15.0,
        ).strip()
        if "WindowsApps\\wsa-ctl.exe" not in lnk_target:
            raise RuntimeError(f"Packaged .lnk did not use version-stable AppExecutionAlias: {lnk_target}")

        # Launch WsaDexProbe WITHOUT reinstalling on upgraded v1.10.1.0 -> must be GREEN (run=2 persisted!)
        dex2_open = g2.call_ctl(
            alias_ctl,
            r"\\.\pipe\WsaDaemon",
            "launch",
            "org.wsa.probe.dex",
            "--width",
            "720",
            "--height",
            "1080",
            "--density",
            "320",
            "--wait-frame",
            timeout=180.0,
        )
        dex2_win = int(dex2_open["windowId"])
        st_v2 = g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "status", timeout=15.0)
        if not str(st_v2.get("packageFullName", "")).startswith("Org.Wsa.Whp.Subsystem_1.10.1.0_x64__"):
            raise RuntimeError(f"Expected upgraded v1.10.1.0 daemon packageFullName, got {st_v2}")

        time.sleep(4.0)
        shot_dex2 = log_dir / "g5-msix-v1.10.1-dex-run2.png"
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "screenshot", str(dex2_win), str(shot_dex2))
        marker2 = detect_d1_marker(shot_dex2)
        if marker2 != "GREEN":
            raise RuntimeError(
                f"Expected GREEN (run=2 userdata persisted across MSIX upgrade!), got {marker2}"
            )
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(dex2_win))

        summary["v2_inplace_upgrade"] = {
            "upgraded_from": "1.10.0.0",
            "upgraded_to": "1.10.1.0",
            "install_location": inst_v2["installLocation"],
            "userdata_preserved_on_disk": True,
            "shortcut_target_stable_alias": lnk_target,
            "dex_run2_marker": marker2,
        }

    finally:
        # 6. Clean MSIX Uninstall & Remove temporary v1.10.1.0 test MSIX (keep primary v1.10.0.0 MSIX artifact)
        print("[G5] Uninstalling MSIX package & auditing zero residual state...", flush=True)
        uninst = run_ps_json(uninstall_msix_ps1, [], timeout=90.0)
        summary["uninstall_cleanup"] = uninst
        if msix_v2_path.is_file():
            msix_v2_path.unlink(missing_ok=True)
        if not uninst.get("ok") or not uninst.get("localStateCleaned"):
            raise RuntimeError(f"MSIX uninstall left residual package or LocalState: {uninst}")

    time.sleep(1.0)
    g2.verify_medium_integrity_and_zero_adb()
    lingering: dict[str, int] = {}
    for exe_name in ("adb.exe", "crosvm.exe", "wsa-daemon.exe", "wsa-window-host.exe"):
        tl = subprocess.check_output(["tasklist.exe", "/FI", f"IMAGENAME eq {exe_name}"], text=True)
        lingering[exe_name] = sum(1 for ln in tl.splitlines() if ln.lower().startswith(exe_name.lower()))
    summary["lingering_processes"] = lingering
    if any(v != 0 for v in lingering.values()):
        raise SystemExit(f"Lingering WSA/ADB processes after G5 uninstall: {lingering}")

    summary["result"] = "PASS"
    (log_dir / "g5-summary.json").write_text(
        json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )
    print("WHP G5 ACCEPTANCE PASSED:", json.dumps(summary, ensure_ascii=False), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
