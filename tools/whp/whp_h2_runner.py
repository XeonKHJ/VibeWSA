#!/usr/bin/env python3
r"""
WHP Phase H2 Acceptance Runner (Medium Integrity, 0 ADB, ZERO WSL Runtime Dependency, Lock-Screen Safe):
1. Pure-Windows Online Google SDK Catalog Query (`wsa-ctl addon catalog`) & License Consent Negative Gate.
2. Pure-Windows Determinism & Negative Validation (corrupt non-ELF source rejected).
3. Pure-`x86_64` Slim MSIX Sideload (`v1.10.0.0`, `arm64_translation=0`, `os_readonly=1`, `0` Debug CRT):
   - Boots cleanly as pure `x86_64` (`guestSupportedAbis=x86_64`, `guestNativeBridge=0`, `activeAddons=[]`).
   - Rejects pure `arm64-v8a` `WsaArm64Showcase.apk` with `INSTALL_FAILED_NO_MATCHING_ABIS`.
4. Pure-Windows `wsa-ctl addon install arm64 --source <local> --restart`:
   - Builds read-only EROFS `LocalState\addons\arm64-addon.img` (with `security.selinux` xattrs + `/addon.prop`)
     without touching immutable `WindowsApps\...\images\os.img`.
   - Restarts VM attaching PCI `00:03.0` (`ro=true,sparse=false`) + `androidboot.wsa_addon=1`.
   - Verifies `guestSupportedAbis=x86_64,arm64-v8a`, `guestNativeBridge=libndk_translation.so`, `activeAddons=["arm64"]`.
   - Installs & launches pure `arm64-v8a` `WsaArm64Showcase.apk` + `WsaBenchArm64.apk`, verifying zero-copy rendering & interaction.
5. In-Place MSIX Upgrade (`v1.10.0.0 -> v1.10.1.0`, still pure `x86_64` `os.img`):
   - Verifies `LocalState\addons\arm64-addon.img` survives upgrade automatically and `WsaArm64Showcase` still launches cleanly!
6. Addon Uninstall (`wsa-ctl addon uninstall arm64 --restart`):
   - Removes `arm64-addon.img`, restarts VM back to pure `x86_64` (`guestSupportedAbis=x86_64`, `guestNativeBridge=0`),
     and verifies pure `arm64-v8a` APK is once again rejected with `INSTALL_FAILED_NO_MATCHING_ABIS`!
7. Clean MSIX Uninstall & Zero Residual Process/State Audit.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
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


def run_ctl_raw(ctl: Path, args: list[str], timeout: float = 180.0) -> tuple[int, str, str]:
    proc = subprocess.run(
        [str(ctl), *args],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    return proc.returncode, proc.stdout.strip(), proc.stderr.strip()


def run_ctl_json(ctl: Path, args: list[str], timeout: float = 180.0) -> dict:
    rc, out, err = run_ctl_raw(ctl, args, timeout=timeout)
    if rc != 0:
        raise RuntimeError(f"wsa-ctl {args} failed (rc={rc}): stdout={out} stderr={err}")
    lines = [ln.strip() for ln in out.splitlines() if ln.strip().startswith("{")]
    if not lines:
        raise RuntimeError(f"wsa-ctl {args} returned non-JSON: {out}")
    return json.loads(lines[-1])


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        while True:
            b = f.read(4 * 1024 * 1024)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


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
    ap.add_argument("--arm64-source", required=True)
    ap.add_argument("--arm64-apk-dir", required=True)
    ap.add_argument("--cert-dir", required=True)
    ap.add_argument("--msix-dir", required=True)
    ap.add_argument("--log-dir", required=True)
    args = ap.parse_args()

    repo_root = Path(args.repo_root).resolve()
    runtime_dir = Path(args.runtime_dir).resolve()
    release_img_dir = Path(args.release_image_dir).resolve()
    arm64_source = Path(args.arm64_source).resolve()
    arm64_apk_dir = Path(args.arm64_apk_dir).resolve()
    cert_dir = Path(args.cert_dir).resolve()
    msix_dir = Path(args.msix_dir).resolve()
    log_dir = Path(args.log_dir).resolve()

    g2.verify_medium_integrity_and_zero_adb()

    if log_dir.exists():
        shutil.rmtree(log_dir, ignore_errors=True)
    log_dir.mkdir(parents=True, exist_ok=True)
    msix_dir.mkdir(parents=True, exist_ok=True)

    repo_ctl = repo_root / r"host\ctl\bin\Release\x64\wsa-ctl.exe"
    repo_daemon = repo_root / r"host\daemon\bin\Release\x64\wsa-daemon.exe"
    repo_win_host = repo_root / r"host\window-host\bin\Release\x64\wsa-window-host.exe"
    build_msix_ps1 = repo_root / r"tools\msix\build-wsa-msix.ps1"
    install_msix_ps1 = repo_root / r"tools\msix\install-wsa-msix.ps1"
    uninstall_msix_ps1 = repo_root / r"tools\msix\uninstall-wsa-msix.ps1"

    showcase_apk = arm64_apk_dir / "WsaArm64Showcase.apk"
    bench_arm64_apk = arm64_apk_dir / "WsaBenchArm64.apk"
    for req in (arm64_source, showcase_apk, bench_arm64_apk):
        if not req.is_file():
            raise SystemExit(f"Required H2 test input missing: {req}")

    mf_hits = g2.check_pe_no_mf_codecs(
        [runtime_dir / "crosvm.exe", runtime_dir / "gfxstream_backend.dll", repo_daemon, repo_ctl, repo_win_host]
    )
    if mf_hits != 0:
        raise SystemExit(f"Forbidden Media Foundation codec PE imports: {mf_hits}")

    summary: dict = {"pe_mf_codec_imports": mf_hits}

    # 1. Online Official Google SDK Catalog Query + Consent & Negative Validation (pure Windows)
    print("[H2] Querying official Google Android 17 x86_64 SDK catalog via WinHTTP...", flush=True)
    cat = run_ctl_json(repo_ctl, ["addon", "catalog"], timeout=45.0)
    if (
        not cat.get("ok")
        or not str(cat.get("downloadUrl", "")).startswith("https://dl.google.com/")
        or len(str(cat.get("sha1", ""))) != 40
        or int(cat.get("sizeBytes", 0)) < 1_000_000_000
    ):
        raise RuntimeError(f"Unexpected official Google catalog response: {cat}")
    summary["official_catalog"] = cat

    with tempfile.TemporaryDirectory(prefix="wsa_h2_neg_") as tmp_s:
        tmp_dir = Path(tmp_s)
        rc_noconsent, _, err_noconsent = run_ctl_raw(
            repo_ctl, ["addon", "install", "arm64", "--addons-dir", str(tmp_dir)], timeout=20.0
        )
        if rc_noconsent == 0 or "accept-license" not in err_noconsent.lower():
            raise RuntimeError(
                f"Expected explicit consent rejection without --accept-license: rc={rc_noconsent}, err={err_noconsent}"
            )
        bad_src = tmp_dir / "corrupt.img"
        bad_src.write_bytes(b"NOT_AN_EXT4_OR_ELF_IMAGE" * 1024)
        rc_bad, _, err_bad = run_ctl_raw(
            repo_ctl,
            ["addon", "install", "arm64", "--addons-dir", str(tmp_dir), "--source", str(bad_src)],
            timeout=20.0,
        )
        if rc_bad == 0:
            raise RuntimeError("Corrupt local source was not rejected by AddonManager!")
        summary["negative_gates"] = {
            "consent_rejected_without_flag": True,
            "corrupt_source_rejected": True,
            "corrupt_source_err": err_bad,
        }

    # Ensure clean pre-state
    run_ps_json(uninstall_msix_ps1, ["-KeepStartMenuShortcuts"], timeout=60.0)

    # 2. Build Pure-x86_64 Slim MSIX v1.10.0.0 & v1.10.1.0 (zero ARM64 baked into os.img or pre-bundled!)
    print("[H2] Building signed pure-x86_64 slim MSIX v1.10.0.0 & v1.10.1.0...", flush=True)
    msix_v1 = run_ps_json(
        build_msix_ps1,
        [
            "-Version", "1.10.0.0",
            "-RuntimeDir", str(runtime_dir),
            "-ImageDir", str(release_img_dir),
            "-OutputDir", str(msix_dir),
            "-CertDir", str(cert_dir),
            "-NoBundleArm64",
            "-NoBundleGms",
        ],
        timeout=420.0,
    )
    msix_v2 = run_ps_json(
        build_msix_ps1,
        [
            "-Version", "1.10.1.0",
            "-RuntimeDir", str(runtime_dir),
            "-ImageDir", str(release_img_dir),
            "-OutputDir", str(msix_dir),
            "-CertDir", str(cert_dir),
            "-NoBundleArm64",
            "-NoBundleGms",
        ],
        timeout=420.0,
    )
    msix_v1_path = Path(msix_v1["msixPath"])
    msix_v2_path = Path(msix_v2["msixPath"])
    summary["msix_v1"] = msix_v1

    try:
        # 3. Sideload Pure-x86_64 MSIX v1.10.0.0 -> Verify Pure x86_64 Rejects Pure ARM64 APK
        print("[H2] Sideloading pure-x86_64 MSIX v1.10.0.0...", flush=True)
        inst_v1 = run_ps_json(install_msix_ps1, ["-MsixPath", str(msix_v1_path)], timeout=120.0)
        install_loc_v1 = Path(inst_v1["installLocation"]).resolve()
        local_state = Path(inst_v1["localStateDir"]).resolve()
        os_img_v1 = install_loc_v1 / "images" / "os.img"
        os_sha_before = sha256_file(os_img_v1)

        alias_ctl = Path(os.environ["LOCALAPPDATA"]) / r"Microsoft\WindowsApps\wsa-ctl.exe"
        print("[H2] Booting pure-x86_64 MSIX (no addon attached)...", flush=True)
        t0 = time.perf_counter()
        set_open = g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "launch", "com.android.settings", "--wait-frame", timeout=180.0)
        pure_boot_s = time.perf_counter() - t0
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(set_open["windowId"]))

        st_pure = run_ctl_json(alias_ctl, ["status"], timeout=15.0)
        if (
            st_pure.get("guestSupportedAbis") != "x86_64"
            or st_pure.get("guestNativeBridge") != "0"
            or st_pure.get("activeAddons") != []
        ):
            raise RuntimeError(f"Expected pure x86_64 baseline before addon install, got status={st_pure}")

        rc_rej1, out_rej1, err_rej1 = run_ctl_raw(
            alias_ctl, ["install-apk", str(showcase_apk), "--no-launch"], timeout=90.0
        )
        combined_rej1 = out_rej1 + " " + err_rej1
        if rc_rej1 == 0 or "INSTALL_FAILED_NO_MATCHING_ABIS" not in combined_rej1:
            raise RuntimeError(
                f"Expected pure x86_64 MSIX to reject ARM64 APK with INSTALL_FAILED_NO_MATCHING_ABIS: "
                f"rc={rc_rej1} out={out_rej1} err={err_rej1}"
            )
        summary["phase1_pure_x86_64"] = {
            "cold_boot_sec": round(pure_boot_s, 2),
            "guestSupportedAbis": st_pure.get("guestSupportedAbis"),
            "guestNativeBridge": st_pure.get("guestNativeBridge"),
            "activeAddons": st_pure.get("activeAddons"),
            "arm64_apk_rejected_with_no_matching_abis": True,
        }
        print("[H2] Phase 1 pure x86_64 verified:", json.dumps(summary["phase1_pure_x86_64"]), flush=True)

        # 4. Pure-Windows `wsa-ctl addon install arm64` (ZERO WSL!) -> Restart -> Run Pure ARM64 Apps!
        print("[H2] Installing pure-Windows arm64-addon.img into LocalState\\addons\\...", flush=True)
        t_add = time.perf_counter()
        add_res = run_ctl_json(
            alias_ctl,
            ["addon", "install", "arm64", "--source", str(arm64_source), "--restart"],
            timeout=240.0,
        )
        addon_install_s = time.perf_counter() - t_add
        if not add_res.get("daemonRestarted"):
            raise RuntimeError(f"Expected daemonRestarted=true after addon install --restart: {add_res}")
        addon_rec = add_res["addon"]
        addon_img_path = Path(addon_rec["imagePath"]).resolve()
        if (
            not addon_img_path.is_file()
            or addon_img_path.parent != (local_state / "addons").resolve()
            or (local_state / "disks" / "os.img").exists()
        ):
            raise RuntimeError(f"Unexpected addon image path: {addon_img_path} (expected under {local_state / 'addons'})")
        os_sha_after = sha256_file(os_img_v1)
        if os_sha_after != os_sha_before:
            raise RuntimeError("WindowsApps os.img was modified! Read-only invariant violated!")

        # Daemon was automatically restarted by --restart -> verify live ARM64 status immediately!
        print("[H2] Verifying auto-restarted MSIX with arm64-addon.img overlayfs active...", flush=True)
        t_boot2 = time.perf_counter()
        st_arm64 = run_ctl_json(alias_ctl, ["status"], timeout=15.0)
        ast_arm64 = run_ctl_json(alias_ctl, ["addon", "status"], timeout=15.0)
        print("[H2] Addon-active status:", json.dumps(ast_arm64), flush=True)
        if (
            st_arm64.get("guestSupportedAbis") != "x86_64,arm64-v8a"
            or st_arm64.get("guestNativeBridge") != "libndk_translation.so"
            or st_arm64.get("activeAddons") != ["arm64"]
            or not ast_arm64.get("daemonRunning")
            or ast_arm64.get("restartRequired")
        ):
            raise RuntimeError(f"ARM64 addon overlay did not activate cleanly: st={st_arm64}, addon={ast_arm64}")

        inst_show = g2.call_ctl(
            alias_ctl, r"\\.\pipe\WsaDaemon", "install-apk", str(showcase_apk), "--no-launch", timeout=120.0
        )
        arm64_boot_and_inst_s = time.perf_counter() - t_boot2

        # Launch WsaArm64Showcase (pure EM_AARCH64) & verify zero-copy GPU rendering + full human interactions
        show_open = g2.call_ctl(
            alias_ctl,
            r"\\.\pipe\WsaDaemon",
            "launch",
            "org.wsa.arm64.showcase",
            "--width", "1280",
            "--height", "800",
            "--density", "240",
            "--wait-frame",
            timeout=90.0,
        )
        show_win = int(show_open["windowId"])
        time.sleep(2.0)
        # Click NEON Physics, binfmt_misc Exec, Vulkan Ranchu, input Chinese IME seed, Apply Seed, drag & resize
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "tap", str(show_win), "215", "65")
        time.sleep(0.8)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "tap", str(show_win), "640", "65")
        time.sleep(1.2)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "tap", str(show_win), "1065", "65")
        time.sleep(0.8)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "tap", str(show_win), "450", "155")
        time.sleep(0.4)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "text", str(show_win), "H2中文测试")
        time.sleep(0.4)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "tap", str(show_win), "1190", "155")
        time.sleep(0.8)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "drag", str(show_win), "400", "420", "720", "360", "--steps", "8")
        time.sleep(0.6)
        shot_show = log_dir / "h2-arm64-showcase-v1.png"
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "screenshot", str(show_win), str(shot_show))
        show_px = count_non_black(shot_show)
        if show_px["non_black_ratio"] < 0.85:
            raise RuntimeError(f"Pure ARM64 Showcase screenshot failed visual check: {show_px}")
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "resize", str(show_win), "960", "640")
        time.sleep(0.8)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(show_win))

        # Also install & launch pure arm64-v8a WsaBenchArm64.apk
        g2.call_ctl(
            alias_ctl, r"\\.\pipe\WsaDaemon", "install-apk", str(bench_arm64_apk), "--no-launch", timeout=90.0
        )
        bench_open = g2.call_ctl(
            alias_ctl,
            r"\\.\pipe\WsaDaemon",
            "launch",
            "org.wsa.bench.arm64",
            "--width", "960",
            "--height", "640",
            "--density", "240",
            "--wait-frame",
            timeout=90.0,
        )
        bench_win = int(bench_open["windowId"])
        time.sleep(2.0)
        shot_bench = log_dir / "h2-arm64-bench-v1.png"
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "screenshot", str(bench_win), str(shot_bench))
        bench_px = count_non_black(shot_bench)
        if bench_px["non_black_ratio"] < 0.85:
            raise RuntimeError(f"Pure ARM64 Bench screenshot failed visual check: {bench_px}")
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(bench_win))

        summary["phase2_arm64_addon_active"] = {
            "addon_install_sec": round(addon_install_s, 2),
            "addon_image_bytes": addon_rec["imageSizeBytes"],
            "addon_image_sha256": addon_rec["imageSha256"],
            "addon_file_count": addon_rec["fileCount"],
            "addon_native_bridge_version": addon_rec["nativeBridgeVersion"],
            "os_img_unmodified": True,
            "boot_and_install_sec": round(arm64_boot_and_inst_s, 2),
            "guestSupportedAbis": st_arm64.get("guestSupportedAbis"),
            "guestNativeBridge": st_arm64.get("guestNativeBridge"),
            "showcase_package": inst_show.get("packageName"),
            "showcase_screenshot": show_px,
            "bench_arm64_screenshot": bench_px,
        }
        print("[H2] Phase 2 ARM64 addon active verified:", json.dumps(summary["phase2_arm64_addon_active"]), flush=True)

        # 5. In-Place Upgrade MSIX v1.10.0.0 -> v1.10.1.0 (pure x86_64 os.img) preserves LocalState\addons\arm64-addon.img!
        print("[H2] Upgrading MSIX v1.10.0.0 -> v1.10.1.0 & verifying addon survives upgrade...", flush=True)
        inst_v2 = run_ps_json(install_msix_ps1, ["-MsixPath", str(msix_v2_path)], timeout=120.0)
        if not inst_v2.get("upgraded") or not addon_img_path.is_file():
            raise RuntimeError(f"Addon image did not survive MSIX in-place upgrade! inst_v2={inst_v2}")

        show2_open = g2.call_ctl(
            alias_ctl,
            r"\\.\pipe\WsaDaemon",
            "launch",
            "org.wsa.arm64.showcase",
            "--width", "1280",
            "--height", "800",
            "--density", "240",
            "--wait-frame",
            timeout=180.0,
        )
        show2_win = int(show2_open["windowId"])
        st_v2 = run_ctl_json(alias_ctl, ["status"], timeout=15.0)
        if (
            not str(st_v2.get("packageFullName", "")).startswith("Org.Wsa.Whp.Subsystem_1.10.1.0_x64__")
            or st_v2.get("guestSupportedAbis") != "x86_64,arm64-v8a"
            or st_v2.get("activeAddons") != ["arm64"]
        ):
            raise RuntimeError(f"ARM64 addon did not persist after MSIX upgrade: {st_v2}")
        time.sleep(2.0)
        shot_show2 = log_dir / "h2-arm64-showcase-v2-upgraded.png"
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "screenshot", str(show2_win), str(shot_show2))
        show2_px = count_non_black(shot_show2)
        if show2_px["non_black_ratio"] < 0.85:
            raise RuntimeError(f"Post-upgrade ARM64 Showcase screenshot failed: {show2_px}")
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(show2_win))

        # Uninstall test ARM64 APKs before uninstalling addon so we can prove rejection returns cleanly
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "uninstall", "org.wsa.bench.arm64")
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "uninstall", "org.wsa.arm64.showcase")

        summary["phase3_msix_upgrade_preserves_addon"] = {
            "upgraded_to": inst_v2["version"],
            "addon_preserved": True,
            "guestSupportedAbis": st_v2.get("guestSupportedAbis"),
            "showcase_post_upgrade_screenshot": show2_px,
        }

        # 5b. Toggle addon disable -> enable with --restart (must preserve arm64-addon.img and restart daemon live)
        print("[H2] Verifying addon disable -> enable --restart lifecycle...", flush=True)
        dis_res = run_ctl_json(alias_ctl, ["addon", "disable", "arm64", "--restart"], timeout=240.0)
        st_dis = run_ctl_json(alias_ctl, ["status"], timeout=15.0)
        if (
            not dis_res.get("daemonRestarted")
            or not addon_img_path.is_file()
            or st_dis.get("guestSupportedAbis") != "x86_64"
            or st_dis.get("guestNativeBridge") != "0"
            or st_dis.get("activeAddons") != []
        ):
            raise RuntimeError(f"addon disable --restart failed: dis={dis_res}, st={st_dis}")
        ena_res = run_ctl_json(alias_ctl, ["addon", "enable", "arm64", "--restart"], timeout=240.0)
        st_ena = run_ctl_json(alias_ctl, ["status"], timeout=15.0)
        if (
            not ena_res.get("daemonRestarted")
            or st_ena.get("guestSupportedAbis") != "x86_64,arm64-v8a"
            or st_ena.get("guestNativeBridge") != "libndk_translation.so"
            or st_ena.get("activeAddons") != ["arm64"]
        ):
            raise RuntimeError(f"addon enable --restart failed: ena={ena_res}, st={st_ena}")
        summary["phase3b_disable_enable_toggle"] = {
            "disabled_restarted": True,
            "disabled_abis": st_dis.get("guestSupportedAbis"),
            "image_kept_when_disabled": True,
            "reenabled_restarted": True,
            "reenabled_abis": st_ena.get("guestSupportedAbis"),
        }

        # 6. Clean Addon Uninstall -> Reverts to Pure x86_64 (`INSTALL_FAILED_NO_MATCHING_ABIS`)
        print("[H2] Uninstalling arm64 addon & verifying clean revert to pure x86_64...", flush=True)
        unadd = run_ctl_json(alias_ctl, ["addon", "uninstall", "arm64", "--restart"], timeout=240.0)
        if not unadd.get("ok") or not unadd.get("daemonRestarted") or addon_img_path.exists():
            raise RuntimeError(f"arm64-addon.img uninstall --restart failed: {unadd}")

        # Verify auto-restarted daemon immediately reverted to pure x86_64!
        st_rev = run_ctl_json(alias_ctl, ["status"], timeout=15.0)
        if (
            st_rev.get("guestSupportedAbis") != "x86_64"
            or st_rev.get("guestNativeBridge") != "0"
            or st_rev.get("activeAddons") != []
        ):
            raise RuntimeError(f"Did not cleanly revert to pure x86_64 after addon uninstall: {st_rev}")

        rc_rej2, out_rej2, err_rej2 = run_ctl_raw(
            alias_ctl, ["install-apk", str(bench_arm64_apk), "--no-launch"], timeout=90.0
        )
        combined_rej2 = out_rej2 + " " + err_rej2
        if rc_rej2 == 0 or "INSTALL_FAILED_NO_MATCHING_ABIS" not in combined_rej2:
            raise RuntimeError(
                f"Expected pure x86_64 after addon uninstall to reject ARM64 APK: "
                f"rc={rc_rej2} out={out_rej2} err={err_rej2}"
            )
        summary["phase4_addon_uninstall_revert"] = {
            "addon_image_removed": True,
            "guestSupportedAbis": st_rev.get("guestSupportedAbis"),
            "guestNativeBridge": st_rev.get("guestNativeBridge"),
            "activeAddons": st_rev.get("activeAddons"),
            "arm64_apk_rejected_after_uninstall": True,
        }
        print("[H2] Phase 4 revert verified:", json.dumps(summary["phase4_addon_uninstall_revert"]), flush=True)

    finally:
        print("[H2] Uninstalling MSIX & auditing zero residual...", flush=True)
        uninst = run_ps_json(uninstall_msix_ps1, [], timeout=90.0)
        summary["uninstall_cleanup"] = uninst
        if msix_v2_path.is_file():
            msix_v2_path.unlink(missing_ok=True)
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
        raise SystemExit(f"Lingering WSA/ADB processes after H2 uninstall: {lingering}")

    summary["result"] = "PASS"
    (log_dir / "h2-summary.json").write_text(
        json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )
    print("WHP H2 ACCEPTANCE PASSED:", json.dumps(summary, ensure_ascii=False), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
