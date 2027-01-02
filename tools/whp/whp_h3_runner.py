#!/usr/bin/env python3
"""Windows Medium-Integrity WHP H3 acceptance runner:
Optional minimal Pico/Core Google Play + GMS addon (gms-addon.img, pure Windows, 0 WSL),
Protocol v1.11 per-app auto-detection, active GMS window refcount, two-stage progressive
memory governance (Stage 1 cgroup v2 freezer + MADV_PAGEOUT swap to zram0 + <100 ms warm
resume; Stage 2 pm disable 0 processes / 0 RAM), per-app 3-state override (auto|force_on|
force_off), arm64+gms multi-addon merge, and clean uninstall (0 ADB).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
import whp_g2_runner as g2  # noqa: E402


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            b = f.read(4 * 1024 * 1024)
            if not b:
                break
            h.update(b)
    return h.hexdigest().lower()


def run_ps_json(script: Path, extra_args: list[str], timeout: float = 420.0) -> dict:
    cmd = [
        "powershell.exe",
        "-NoProfile",
        "-ExecutionPolicy",
        "Bypass",
        "-File",
        str(script),
        *extra_args,
    ]
    proc = subprocess.run(
        cmd,
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"{script.name} failed rc={proc.returncode}\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )
    for line in reversed(proc.stdout.splitlines()):
        s = line.strip()
        if s.startswith("{") and s.endswith("}"):
            return json.loads(s)
    raise RuntimeError(f"No JSON output from {script.name}:\n{proc.stdout}\n{proc.stderr}")


def run_ctl_raw(ctl: Path, args: list[str], timeout: float = 180.0) -> tuple[int, str, str]:
    proc = subprocess.run(
        [str(ctl), *args],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    return proc.returncode, proc.stdout.strip(), proc.stderr.strip()


def run_ctl_json(ctl: Path, args: list[str], timeout: float = 180.0) -> dict:
    rc, out, err = run_ctl_raw(ctl, args, timeout=timeout)
    if rc != 0:
        raise RuntimeError(f"wsa-ctl {' '.join(args)} failed rc={rc}\nSTDOUT:\n{out}\nSTDERR:\n{err}")
    for line in reversed(out.splitlines()):
        s = line.strip()
        if s.startswith("{") and s.endswith("}"):
            return json.loads(s)
    raise RuntimeError(f"wsa-ctl {' '.join(args)} produced no JSON:\n{out}\n{err}")


def count_non_black(png_path: Path) -> dict:
    raw = png_path.read_bytes()
    if raw[:8] != b"\x89PNG\r\n\x1a\n":
        raise RuntimeError(f"Not a PNG: {png_path}")
    pos = 8
    width = height = 0
    color_type = 6
    idat = bytearray()
    while pos + 8 <= len(raw):
        ln, ctype = struct.unpack(">I4s", raw[pos : pos + 8])
        data = raw[pos + 8 : pos + 8 + ln]
        pos += 12 + ln
        if ctype == b"IHDR":
            width, height, _bit_depth, color_type = struct.unpack(">IIBB", data[:10])
        elif ctype == b"IDAT":
            idat.extend(data)
        elif ctype == b"IEND":
            break
    bpp = 4 if color_type == 6 else 3
    stride = width * bpp
    dec = zlib.decompress(bytes(idat))
    prev_row = bytes(stride)
    total = 0
    non_black = 0
    distinct_colors: set[tuple[int, int, int]] = set()
    for y in range(height):
        row_start = y * (stride + 1)
        ftype = dec[row_start]
        src = dec[row_start + 1 : row_start + 1 + stride]
        cur = bytearray(stride)
        if ftype == 0:
            cur[:] = src
        elif ftype == 1:  # Sub
            for i in range(stride):
                a = cur[i - bpp] if i >= bpp else 0
                cur[i] = (src[i] + a) & 0xFF
        elif ftype == 2:  # Up
            for i in range(stride):
                cur[i] = (src[i] + prev_row[i]) & 0xFF
        elif ftype == 3:  # Average
            for i in range(stride):
                a = cur[i - bpp] if i >= bpp else 0
                cur[i] = (src[i] + ((a + prev_row[i]) >> 1)) & 0xFF
        elif ftype == 4:  # Paeth
            for i in range(stride):
                a = cur[i - bpp] if i >= bpp else 0
                b = prev_row[i]
                c = prev_row[i - bpp] if i >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                cur[i] = (src[i] + pr) & 0xFF
        else:
            raise RuntimeError(f"Unsupported PNG filter {ftype} in {png_path}")
        if y % 4 == 0:
            for x in range(0, width, 4):
                px = x * bpp
                r, g, b = cur[px], cur[px + 1], cur[px + 2]
                total += 1
                if r > 8 or g > 8 or b > 8:
                    non_black += 1
                if len(distinct_colors) < 64:
                    distinct_colors.add((r >> 4, g >> 4, b >> 4))
        prev_row = bytes(cur)
    return {
        "width": width,
        "height": height,
        "non_black_ratio": round(non_black / max(1, total), 4),
        "distinct_quantized_colors": len(distinct_colors),
    }


def wait_gms_state(ctl: Path, want_state: str, timeout_s: float = 35.0) -> dict:
    deadline = time.time() + timeout_s
    last = {}
    while time.time() < deadline:
        last = run_ctl_json(ctl, ["gms", "status"], timeout=20.0)
        if last.get("gmsState") == want_state:
            return last
        time.sleep(1.0)
    raise RuntimeError(f"Timed out waiting for gmsState={want_state}; last={json.dumps(last)}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", required=True)
    parser.add_argument("--runtime-dir", required=True)
    parser.add_argument("--release-image-dir", required=True)
    parser.add_argument("--gms-source", required=True)
    parser.add_argument("--arm64-source", required=True)
    parser.add_argument("--test-apk-dir", required=True)
    parser.add_argument("--cert-dir", required=True)
    parser.add_argument("--msix-dir", required=True)
    parser.add_argument("--log-dir", required=True)
    args = parser.parse_args()

    repo = Path(args.repo_root).resolve()
    runtime_dir = Path(args.runtime_dir).resolve()
    release_image_dir = Path(args.release_image_dir).resolve()
    gms_source = Path(args.gms_source).resolve()
    arm64_source = Path(args.arm64_source).resolve()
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

    dex_apk = test_apk_dir / "WsaDexProbe.apk"
    gms_probe_apk = test_apk_dir / "WsaGmsProbe.apk"
    for p in (ctl_repo, daemon_repo, winhost_repo, gms_source, arm64_source, dex_apk, gms_probe_apk):
        if not p.is_file():
            raise RuntimeError(f"Required H3 input missing: {p}")

    # Verify 0 Media Foundation codec imports on display path PEs
    mf_hits = g2.check_pe_no_mf_codecs([
        daemon_repo,
        winhost_repo,
        runtime_dir / "crosvm.exe",
        runtime_dir / "gfxstream_backend.dll",
    ])
    if mf_hits:
        raise RuntimeError(f"Forbidden Media Foundation codec imports detected: {mf_hits}")

    summary: dict = {"pe_mf_codec_imports": 0}

    # 1. Negative gates for GMS addon: missing --accept-license & corrupt local source
    tmp_neg = Path(tempfile.mkdtemp(prefix="wsa_h3_neg_"))
    try:
        rc_noconsent, _, err_noconsent = run_ctl_raw(
            ctl_repo, ["addon", "install", "gms", "--addons-dir", str(tmp_neg)], timeout=30.0
        )
        if rc_noconsent == 0 or "accept-license" not in err_noconsent.lower():
            raise RuntimeError(
                f"Expected GMS consent gate rejection without --accept-license, got rc={rc_noconsent} err={err_noconsent}"
            )
        corrupt = tmp_neg / "corrupt.img"
        corrupt.write_bytes(b"NOT_A_VALID_GMS_IMAGE" * 256)
        rc_bad, _, err_bad = run_ctl_raw(
            ctl_repo,
            ["addon", "install", "gms", "--addons-dir", str(tmp_neg), "--source", str(corrupt)],
            timeout=30.0,
        )
        leaked_work = [x.name for x in tmp_neg.iterdir() if x.name.startswith(".work_")]
        if rc_bad == 0 or leaked_work:
            raise RuntimeError(f"Corrupt GMS source gate failed: rc={rc_bad}, err={err_bad}, leaked={leaked_work}")
        summary["negative_gates"] = {
            "consent_rejected_without_flag": True,
            "play_integrity_disclosed": "play integrity" in err_noconsent.lower(),
            "corrupt_source_rejected": True,
            "leaked_work_dirs": leaked_work,
        }
    finally:
        shutil.rmtree(tmp_neg, ignore_errors=True)

    # 2. Build & sideload pure-x86_64 slim MSIX v1.11.0.0
    print("[H3] Building signed pure-x86_64 slim MSIX v1.11.0.0...", flush=True)
    msix_v1 = run_ps_json(
        build_msix_ps1,
        [
            "-Version", "1.11.0.0",
            "-RuntimeDir", str(runtime_dir),
            "-ImageDir", str(release_image_dir),
            "-CertDir", str(cert_dir),
            "-OutputDir", str(msix_dir),
            "-NoBundleArm64",
            "-NoBundleGms",
        ],
        timeout=420.0,
    )
    if msix_v1.get("debugCrtDllCount", -1) != 0 or not msix_v1.get("osReadOnly"):
        raise RuntimeError(f"Unexpected MSIX hygiene metadata: {msix_v1}")
    summary["msix"] = msix_v1

    alias_ctl = Path(os.environ["LOCALAPPDATA"]) / "Microsoft" / "WindowsApps" / "wsa-ctl.exe"
    run_ps_json(uninstall_msix_ps1, [], timeout=90.0)

    try:
        print("[H3] Sideloading MSIX v1.11.0.0...", flush=True)
        inst = run_ps_json(install_msix_ps1, ["-MsixPath", msix_v1["msixPath"]], timeout=120.0)
        install_loc = Path(inst["installLocation"])
        local_state = Path(inst["localStateDir"])
        os_img = install_loc / "images" / "os.img"
        os_sha_before = sha256_file(os_img)

        # Phase 1: Pure-Windows gms-addon.img install (zero WSL!)
        print("[H3] Installing pure-Windows minimal Pico/Core gms-addon.img...", flush=True)
        t_gms = time.perf_counter()
        gms_add = run_ctl_json(
            alias_ctl,
            ["addon", "install", "gms", "--source", str(gms_source), "--addons-dir", str(local_state / "addons")],
            timeout=360.0,
        )
        gms_build_s = time.perf_counter() - t_gms
        gms_rec = gms_add["addon"]
        gms_img_path = Path(gms_rec["imagePath"]).resolve()
        if not gms_img_path.is_file() or gms_img_path.parent != (local_state / "addons").resolve():
            raise RuntimeError(f"Unexpected gms-addon.img path: {gms_img_path}")
        if sha256_file(os_img) != os_sha_before:
            raise RuntimeError("WindowsApps os.img was modified!")

        # Boot MSIX with gms-addon.img active (launching non-GMS Settings first!)
        print("[H3] Booting MSIX with gms-addon.img attached (opening non-GMS Settings)...", flush=True)
        t_boot = time.perf_counter()
        set_open = g2.call_ctl(
            alias_ctl, r"\\.\pipe\WsaDaemon", "launch", "com.android.settings", "--wait-frame", timeout=240.0
        )
        cold_boot_s = time.perf_counter() - t_boot
        set_win = int(set_open["windowId"])

        st0 = run_ctl_json(alias_ctl, ["status"], timeout=15.0)
        gms0 = run_ctl_json(alias_ctl, ["gms", "status"], timeout=20.0)
        print("[H3] Initial status (non-GMS Settings open):", json.dumps(gms0), flush=True)
        if (
            st0.get("protocolMinor") != 11
            or not gms0.get("gmsInstalled")
            or gms0.get("gmsState") != "disabled"
            or gms0.get("gmsProcCount") != 0
            or gms0.get("gmsRssKb") != 0
            or not gms0.get("freezerSupported")
            or gms0.get("zramTotalKb", 0) <= 0
        ):
            raise RuntimeError(f"Initial GMS disabled/zram/freezer gate failed: st={st0}, gms={gms0}")
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(set_win))

        summary["phase1_gms_addon_install"] = {
            "build_sec": round(gms_build_s, 2),
            "image_bytes": gms_rec["imageSizeBytes"],
            "image_sha256": gms_rec["imageSha256"],
            "file_count": gms_rec["fileCount"],
            "os_img_unmodified": True,
            "cold_boot_sec": round(cold_boot_s, 2),
            "protocol_minor": st0.get("protocolMinor"),
            "initial_gms_state": gms0.get("gmsState"),
            "initial_gms_proc_count": gms0.get("gmsProcCount"),
            "initial_gms_rss_kb": gms0.get("gmsRssKb"),
            "freezer_supported": gms0.get("freezerSupported"),
            "zram_total_kb": gms0.get("zramTotalKb"),
        }

        # Phase 2: Non-GMS app (WsaDexProbe) keeps GMS disabled at 0 RAM, while Play Store stays listed!
        print("[H3] Phase 2: Verifying non-GMS app keeps GMS disabled (0 RAM)...", flush=True)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "install-apk", str(dex_apk), "--no-launch", timeout=90.0)
        dex_insp = run_ctl_json(alias_ctl, ["gms", "status", "--package", "org.wsa.probe.dex"], timeout=20.0)
        if dex_insp.get("inspectedPackage", {}).get("detectedRequiresGms") is not False:
            raise RuntimeError(f"Expected WsaDexProbe detectedRequiresGms=false: {dex_insp}")

        apps_resp = run_ctl_json(alias_ctl, ["list-apps"], timeout=20.0)
        vending_listed = any(
            a.get("packageName") == "com.android.vending" for a in apps_resp.get("apps", [])
        )
        if not vending_listed:
            raise RuntimeError("Google Play Store (com.android.vending) missing from list-apps while disabled!")

        dex_open = g2.call_ctl(
            alias_ctl, r"\\.\pipe\WsaDaemon", "launch", "org.wsa.probe.dex", "--wait-frame", timeout=90.0
        )
        time.sleep(1.5)
        gms_during_dex = run_ctl_json(alias_ctl, ["gms", "status"], timeout=20.0)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(dex_open["windowId"]))
        if (
            gms_during_dex.get("gmsState") != "disabled"
            or gms_during_dex.get("gmsProcCount") != 0
            or gms_during_dex.get("gmsRssKb") != 0
        ):
            raise RuntimeError(f"Non-GMS app unexpectedly woke GMS: {gms_during_dex}")
        summary["phase2_non_gms_stays_disabled"] = {
            "play_store_listed_while_disabled": vending_listed,
            "dex_detected_requires_gms": False,
            "gms_state_during_dex": gms_during_dex.get("gmsState"),
            "gms_proc_count_during_dex": gms_during_dex.get("gmsProcCount"),
            "gms_rss_kb_during_dex": gms_during_dex.get("gmsRssKb"),
        }

        # Phase 3: Launch Google Play Store (com.android.vending) -> auto-wakes GMS & renders zero-copy!
        print("[H3] Phase 3: Launching Google Play Store zero-copy...", flush=True)
        play_open = g2.call_ctl(
            alias_ctl,
            r"\\.\pipe\WsaDaemon",
            "launch",
            "com.android.vending",
            "--width", "1280",
            "--height", "800",
            "--density", "240",
            "--wait-frame",
            timeout=120.0,
        )
        play_win = int(play_open["windowId"])
        shot_play = log_dir / "h3-playstore-zerocopy.png"
        play_px: dict = {}
        play_deadline = time.time() + 25.0
        while True:
            time.sleep(2.5)
            g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "screenshot", str(play_win), str(shot_play))
            play_px = count_non_black(shot_play)
            if play_px.get("non_black_ratio", 0.0) >= 0.80 and play_px.get("distinct_quantized_colors", 0) >= 20:
                break
            if time.time() >= play_deadline:
                break
        gms_play = run_ctl_json(alias_ctl, ["gms", "status"], timeout=20.0)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(play_win))
        if (
            gms_play.get("gmsState") != "active"
            or gms_play.get("activeGmsRefCount") != 1
            or gms_play.get("gmsProcCount", 0) < 1
            or play_px.get("non_black_ratio", 0.0) < 0.80
            or play_px.get("distinct_quantized_colors", 0) < 20
        ):
            raise RuntimeError(f"Google Play Store launch verification failed: gms={gms_play}, px={play_px}")
        summary["phase3_play_store_zerocopy"] = {
            "gms_state": gms_play.get("gmsState"),
            "active_refcount": gms_play.get("activeGmsRefCount"),
            "gms_proc_count": gms_play.get("gmsProcCount"),
            "gms_rss_kb": gms_play.get("gmsRssKb"),
            "screenshot": play_px,
        }
        print("[H3] Phase 3 Play Store verified:", json.dumps(summary["phase3_play_store_zerocopy"]), flush=True)

        # Phase 4: Auto-detection (WsaGmsProbe), Refcount, Stage 1 Freeze+Swap, <100ms Warm Resume, Stage 2 Disable
        print("[H3] Phase 4: Testing auto-detect, refcount, Stage 1 freeze/swap, <100ms resume, Stage 2 disable...", flush=True)
        run_ctl_json(alias_ctl, ["gms", "disable"], timeout=35.0)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "install-apk", str(gms_probe_apk), "--no-launch", timeout=90.0)
        probe_insp = run_ctl_json(alias_ctl, ["gms", "status", "--package", "org.wsa.probe.gms"], timeout=20.0)
        if not probe_insp.get("inspectedPackage", {}).get("detectedRequiresGms"):
            raise RuntimeError(f"Expected WsaGmsProbe detectedRequiresGms=true: {probe_insp}")

        # Verify atomic validation on rejected combined SetGmsControl (must not partially mutate state)
        gms_pre_bad = run_ctl_json(alias_ctl, ["gms", "status"], timeout=20.0)
        rc_bad_cfg, _, _ = run_ctl_raw(
            alias_ctl, ["gms", "config", "--freeze-delay", "60", "--disable-delay", "20"], timeout=20.0
        )
        gms_post_bad = run_ctl_json(alias_ctl, ["gms", "status"], timeout=20.0)
        if (
            rc_bad_cfg == 0
            or gms_post_bad.get("stage1FreezeDelaySec") != gms_pre_bad.get("stage1FreezeDelaySec")
            or gms_post_bad.get("stage2DisableDelaySec") != gms_pre_bad.get("stage2DisableDelaySec")
        ):
            raise RuntimeError(
                f"Rejected combined gms config mutated state: rc={rc_bad_cfg}, "
                f"before={(gms_pre_bad.get('stage1FreezeDelaySec'), gms_pre_bad.get('stage2DisableDelaySec'))}, "
                f"after={(gms_post_bad.get('stage1FreezeDelaySec'), gms_post_bad.get('stage2DisableDelaySec'))}"
            )

        # Configure responsive test timers (Stage 1 = 5s, Stage 2 = 18s)
        run_ctl_json(alias_ctl, ["gms", "config", "--freeze-delay", "5", "--disable-delay", "18"], timeout=20.0)

        # Launch WsaGmsProbe -> auto-wakes GMS from disabled!
        p1_open = g2.call_ctl(
            alias_ctl,
            r"\\.\pipe\WsaDaemon",
            "launch",
            "org.wsa.probe.gms",
            "--width", "960",
            "--height", "640",
            "--density", "240",
            "--wait-frame",
            timeout=90.0,
        )
        p1_win = int(p1_open["windowId"])
        # Open Play Store concurrently to ensure GmsCore process is actively running & test refcount=2
        p2_open = g2.call_ctl(
            alias_ctl,
            r"\\.\pipe\WsaDaemon",
            "launch",
            "com.android.vending",
            "--width", "1024",
            "--height", "720",
            "--density", "240",
            "--wait-frame",
            timeout=90.0,
        )
        p2_win = int(p2_open["windowId"])
        time.sleep(5.0)
        gms_ref2 = run_ctl_json(alias_ctl, ["gms", "status"], timeout=20.0)
        if gms_ref2.get("activeGmsRefCount") != 2:
            raise RuntimeError(f"Expected activeGmsRefCount==2 with 2 GMS windows open: {gms_ref2}")

        shot_probe = log_dir / "h3-gms-probe-active.png"
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "screenshot", str(p1_win), str(shot_probe))
        probe_px = count_non_black(shot_probe)

        # Close Play Store -> refcount drops 2 -> 1, GMS stays active!
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(p2_win))
        time.sleep(1.5)
        gms_active = run_ctl_json(alias_ctl, ["gms", "status"], timeout=20.0)
        if (
            gms_active.get("activeGmsRefCount") != 1
            or gms_active.get("gmsState") != "active"
            or gms_active.get("gmsProcCount", 0) < 1
            or gms_active.get("gmsRssKb", 0) <= 0
        ):
            raise RuntimeError(f"Expected GMS active with refcount=1: {gms_active}")

        rss_active = gms_active["gmsRssKb"]
        swap_active = gms_active["gmsSwapKb"]
        pid_active = gms_active["gmsPid"]

        # Close WsaGmsProbe -> refcount drops to 0 -> wait for Stage 1 (frozen + MADV_PAGEOUT swap)!
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(p1_win))
        gms_frozen = wait_gms_state(alias_ctl, "frozen", timeout_s=20.0)
        # Allow compaction stats to settle
        time.sleep(1.0)
        gms_frozen = run_ctl_json(alias_ctl, ["gms", "status"], timeout=20.0)
        rss_frozen = gms_frozen["gmsRssKb"]
        swap_frozen = gms_frozen["gmsSwapKb"]
        if (
            gms_frozen.get("gmsFrozenCount", 0) <= 0
            or gms_frozen.get("gmsFrozenCount") != gms_frozen.get("gmsProcCount")
            or swap_frozen <= swap_active
            or rss_frozen >= rss_active
        ):
            raise RuntimeError(
                f"Stage 1 freeze+swap failed quantitative gate: active=(rss={rss_active}, swap={swap_active}), "
                f"frozen=(rss={rss_frozen}, swap={swap_frozen}, frozen={gms_frozen.get('gmsFrozenCount')}/"
                f"{gms_frozen.get('gmsProcCount')})"
            )

        # Warm Resume from frozen -> launch WsaGmsProbe and assert < 100 ms resume latency!
        p3_open = g2.call_ctl(
            alias_ctl,
            r"\\.\pipe\WsaDaemon",
            "launch",
            "org.wsa.probe.gms",
            "--width", "960",
            "--height", "640",
            "--density", "240",
            "--wait-frame",
            timeout=90.0,
        )
        p3_win = int(p3_open["windowId"])
        gms_resumed = run_ctl_json(alias_ctl, ["gms", "status"], timeout=20.0)
        resume_ms = float(gms_resumed.get("lastResumeLatencyMs", 9999.0))
        if (
            gms_resumed.get("gmsState") != "active"
            or resume_ms <= 0.0
            or resume_ms >= 100.0
            or gms_resumed.get("gmsFrozenCount") != 0
        ):
            raise RuntimeError(
                f"Warm resume < 100 ms gate failed: resume_ms={resume_ms}, gms={gms_resumed}"
            )

        # Close WsaGmsProbe -> wait past Stage 2 (disabled: 0 processes, 0 RAM)!
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(p3_win))
        gms_stage2 = wait_gms_state(alias_ctl, "disabled", timeout_s=35.0)
        if (
            gms_stage2.get("gmsProcCount") != 0
            or gms_stage2.get("gmsPid") != 0
            or gms_stage2.get("gmsRssKb") != 0
            or gms_stage2.get("gmsSwapKb") != 0
        ):
            raise RuntimeError(f"Stage 2 auto-disable 0 RAM gate failed: {gms_stage2}")

        summary["phase4_two_stage_memory_governance"] = {
            "probe_detect_reason": probe_insp["inspectedPackage"]["detectReason"],
            "probe_screenshot": probe_px,
            "refcount_peak": gms_ref2["activeGmsRefCount"],
            "active_pid": pid_active,
            "active_rss_kb": rss_active,
            "active_swap_kb": swap_active,
            "stage1_frozen_procs": f"{gms_frozen['gmsFrozenCount']}/{gms_frozen['gmsProcCount']}",
            "stage1_frozen_rss_kb": rss_frozen,
            "stage1_frozen_swap_kb": swap_frozen,
            "stage1_rss_reduction_pct": round(100.0 * (rss_active - rss_frozen) / max(1, rss_active), 1),
            "warm_resume_latency_ms": resume_ms,
            "warm_resume_same_pid": (gms_resumed.get("gmsPid") == pid_active),
            "stage2_disabled_procs": gms_stage2["gmsProcCount"],
            "stage2_disabled_rss_kb": gms_stage2["gmsRssKb"],
            "stage2_disabled_swap_kb": gms_stage2["gmsSwapKb"],
        }
        print(
            "[H3] Phase 4 Two-Stage Governance verified:",
            json.dumps(summary["phase4_two_stage_memory_governance"]),
            flush=True,
        )

        # Phase 5: Per-app 3-state override (force_off / force_on / auto)
        print("[H3] Phase 5: Testing per-app 3-state GMS override (force_off / force_on / auto)...", flush=True)
        run_ctl_json(alias_ctl, ["gms", "policy", "org.wsa.probe.gms", "force_off"], timeout=20.0)
        fo_open = g2.call_ctl(
            alias_ctl, r"\\.\pipe\WsaDaemon", "launch", "org.wsa.probe.gms", "--wait-frame", timeout=90.0
        )
        time.sleep(1.0)
        gms_fo = run_ctl_json(alias_ctl, ["gms", "status"], timeout=20.0)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(fo_open["windowId"]))
        if gms_fo.get("gmsState") != "disabled" or gms_fo.get("gmsProcCount") != 0:
            raise RuntimeError(f"force_off did not keep GMS disabled: {gms_fo}")

        run_ctl_json(alias_ctl, ["gms", "policy", "org.wsa.probe.dex", "force_on"], timeout=20.0)
        fn_open = g2.call_ctl(
            alias_ctl, r"\\.\pipe\WsaDaemon", "launch", "org.wsa.probe.dex", "--wait-frame", timeout=90.0
        )
        time.sleep(1.5)
        gms_fn = run_ctl_json(alias_ctl, ["gms", "status"], timeout=20.0)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(fn_open["windowId"]))
        if gms_fn.get("gmsState") != "active" or gms_fn.get("activeGmsRefCount") != 1:
            raise RuntimeError(f"force_on did not wake GMS for non-GMS app: {gms_fn}")

        # Restore auto & default timers
        run_ctl_json(alias_ctl, ["gms", "policy", "org.wsa.probe.gms", "auto"], timeout=20.0)
        run_ctl_json(alias_ctl, ["gms", "policy", "org.wsa.probe.dex", "auto"], timeout=20.0)
        run_ctl_json(alias_ctl, ["gms", "config", "--freeze-delay", "30", "--disable-delay", "300"], timeout=20.0)
        run_ctl_json(alias_ctl, ["gms", "disable"], timeout=35.0)
        summary["phase5_per_app_3state_override"] = {
            "force_off_kept_disabled": True,
            "force_on_woke_gms": True,
            "restored_auto": True,
        }

        # Phase 6: Multi-addon merge (arm64 + gms -> active-addons.img)
        print("[H3] Phase 6: Installing arm64 alongside gms (verifying multi-addon merge)...", flush=True)
        arm_add = run_ctl_json(
            alias_ctl,
            ["addon", "install", "arm64", "--source", str(arm64_source), "--restart"],
            timeout=240.0,
        )
        st_both = run_ctl_json(alias_ctl, ["status"], timeout=20.0)
        merged_img = local_state / "addons" / "active-addons.img"
        if (
            not arm_add.get("daemonRestarted")
            or not merged_img.is_file()
            or sorted(st_both.get("activeAddons", [])) != ["arm64", "gms"]
            or st_both.get("guestSupportedAbis") != "x86_64,arm64-v8a"
            or st_both.get("guestNativeBridge") != "libndk_translation.so"
            or not st_both.get("guestGmsInstalled")
        ):
            raise RuntimeError(f"Multi-addon arm64+gms merge failed: add={arm_add}, st={st_both}")
        summary["phase6_multi_addon_arm64_plus_gms"] = {
            "merged_image_bytes": merged_img.stat().st_size,
            "active_addons": st_both.get("activeAddons"),
            "supported_abis": st_both.get("guestSupportedAbis"),
            "native_bridge": st_both.get("guestNativeBridge"),
            "gms_installed": st_both.get("guestGmsInstalled"),
        }

        # Phase 7: Clean GMS uninstall -> guest reverts to gmsInstalled=false while arm64 stays active
        print("[H3] Phase 7: Uninstalling gms addon & verifying clean revert...", flush=True)
        un_gms = run_ctl_json(alias_ctl, ["addon", "uninstall", "gms", "--restart"], timeout=240.0)
        st_nogms = run_ctl_json(alias_ctl, ["status"], timeout=20.0)
        gms_after = run_ctl_json(alias_ctl, ["gms", "status"], timeout=20.0)
        if (
            not un_gms.get("daemonRestarted")
            or gms_img_path.exists()
            or merged_img.exists()
            or st_nogms.get("guestGmsInstalled")
            or gms_after.get("gmsState") != "not_installed"
            or st_nogms.get("activeAddons") != ["arm64"]
        ):
            raise RuntimeError(f"GMS uninstall revert check failed: un={un_gms}, st={st_nogms}, gms={gms_after}")
        summary["phase7_gms_uninstall_revert"] = {
            "gms_image_removed": True,
            "merged_image_removed": True,
            "gms_state_after": gms_after.get("gmsState"),
            "remaining_active_addons": st_nogms.get("activeAddons"),
        }

    finally:
        print("[H3] Uninstalling MSIX & auditing zero residual...", flush=True)
        uninst = run_ps_json(uninstall_msix_ps1, [], timeout=90.0)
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
        raise RuntimeError(f"Lingering WSA/ADB processes after H3: {lingering}")

    summary["result"] = "PASS"
    (log_dir / "h3-summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print("WHP H3 ACCEPTANCE PASSED:", json.dumps(summary), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
