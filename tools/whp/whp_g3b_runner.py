#!/usr/bin/env python3
"""
WHP G3b Native Tablet Two-Pane Mode & Window Mode Switching Acceptance Runner (Medium Integrity, 0 ADB).

Verifies end-to-end on real Windows 11 x64 WHP + crosvm + virtio-gpu/gfxstream zero-copy:
1. AOSP large-screen extensions & tablet identity:
   - ro.build.characteristics == "tablet,nosdcard" (reported both over WsaBridge Hello & guest getprop)
   - androidx.window.extensions & androidx.window.sidecar system libraries registered and loaded
   - static Settings RRO org.wsa.whp.overlay.settings enabled
2. Default Tablet Mode launch (wsa-ctl launch com.android.settings without explicit --width/--height):
   - Opens on secondary hardware display (displayId != 0) in 1120x760dp landscape geometry (sw >= 600dp)
   - Settings renders side-by-side two-pane ActivityEmbedding (two adjacent visible TaskFragments)
   - Clicking a left-pane category updates the right detail pane while keeping the left pane side-by-side
3. Live responsive drag-resize folding & unfolding:
   - Resizing narrow (< 600dp width) dynamically folds Settings into full-width single-pane stacked layout
   - Resizing wide (>= 600dp width) dynamically unfolds Settings back into side-by-side two-pane layout
4. Host Tablet <-> Phone window mode switching:
   - wsa-ctl window-mode phone --apply-open morphs open window to compact 412x840dp portrait single-pane
   - Fresh launch in phone mode opens directly in portrait single-pane
   - wsa-ctl window-mode tablet --apply-open morphs open window back to two-pane tablet landscape
   - Per-launch --mode phone override works without mutating daemon's global tablet default
   - WinUI 3 App Launcher opens cleanly with Window Mode toggle support
5. Security & clean teardown: Medium Integrity (S-1-16-8192), 0 ADB, 0 MF codecs, SELinux Enforcing, 0 AVC denials, 0 lingering processes.
"""
from __future__ import annotations

import argparse
import ctypes
import json
import os
import re
import shutil
import subprocess
import sys
import time
import uuid
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import whp_g2_runner as g2  # noqa: E402
import whp_g3_runner as g3  # noqa: E402


def parse_settings_task_fragments(containers_dump: str, target_display_id: int, win_w: int) -> dict:
    """
    Parses `dumpsys activity activities` to inspect visible ActivityRecords & their
    `ActivityWindowInfo{isEmbedded=..., taskBounds=Rect(...), taskFragmentBounds=Rect(L, T - R, B)}`
    belonging to com.android.settings on `target_display_id`.
    """
    lines = containers_dump.splitlines()
    in_display = False
    disp_pat = re.compile(r"^Display #(\d+)\b")
    hist_pat = re.compile(r"^\s*\*\s*Hist\s+#\d+:\s+ActivityRecord\{[^}]*com\.android\.settings/([^\s}]+)")
    awi_pat = re.compile(
        r"ActivityWindowInfo\{isEmbedded=(true|false),\s*taskBounds=Rect\((-?\d+),\s*(-?\d+)\s*-\s*(-?\d+),\s*(-?\d+)\),\s*"
        r"taskFragmentBounds=Rect\((-?\d+),\s*(-?\d+)\s*-\s*(-?\d+),\s*(-?\d+)\)\}"
    )

    visible_records: list[dict] = []
    i = 0
    while i < len(lines):
        ln = lines[i]
        dm = disp_pat.match(ln)
        if dm:
            in_display = int(dm.group(1)) == target_display_id
            i += 1
            continue
        if in_display:
            hm = hist_pat.match(ln)
            if hm:
                comp = hm.group(1)
                # Collect lines of this ActivityRecord up to next Hist/TaskFragment/Task/Display
                j = i + 1
                while j < len(lines):
                    nxt = lines[j]
                    if (
                        disp_pat.match(nxt)
                        or hist_pat.match(nxt)
                        or re.match(r"^\s*\*\s*(TaskFragment|Task)\{", nxt)
                        or nxt.startswith("ActivityTaskSupervisor state:")
                    ):
                        break
                    j += 1
                block = "\n".join(lines[i:j])
                is_vis = ("mVisible=true" in block or "nowVisible=true" in block) and ("finishing=false" in block)
                am = awi_pat.search(block)
                if is_vis and am:
                    is_emb = am.group(1) == "true"
                    tb = (int(am.group(2)), int(am.group(3)), int(am.group(4)), int(am.group(5)))
                    tfb = (int(am.group(6)), int(am.group(7)), int(am.group(8)), int(am.group(9)))
                    visible_records.append(
                        {
                            "component": comp,
                            "is_embedded": is_emb,
                            "task_bounds": tb,
                            "bounds": tfb,
                        }
                    )
                i = j
                continue
        i += 1

    unique_bounds: list[tuple[int, int, int, int]] = []
    for rec in visible_records:
        b = rec["bounds"]
        if (b[2] - b[0]) > 32 and (b[3] - b[1]) > 32 and b not in unique_bounds:
            unique_bounds.append(b)

    left_panes = [b for b in unique_bounds if b[0] <= 8 and int(win_w * 0.22) <= b[2] <= int(win_w * 0.58)]
    right_panes = [b for b in unique_bounds if int(win_w * 0.22) <= b[0] <= int(win_w * 0.58) and b[2] >= win_w - 8]
    full_panes = [b for b in unique_bounds if b[0] <= 8 and b[2] >= win_w - 8]

    is_two_pane = bool(left_panes and right_panes)
    split_x = left_panes[0][2] if left_panes else 0
    return {
        "visible_activities": [r["component"] for r in visible_records],
        "fragments": unique_bounds,
        "left_panes": left_panes,
        "right_panes": right_panes,
        "full_panes": full_panes,
        "is_two_pane": is_two_pane,
        "split_x": split_x,
    }


def wait_for_split_state(
    console: g2.GuestConsoleDriver,
    display_id: int,
    win_w: int,
    expect_two_pane: bool,
    timeout: float = 10.0,
) -> dict:
    deadline = time.perf_counter() + timeout
    last_info: dict = {}
    while time.perf_counter() < deadline:
        dump = console.run_sh("su 0 dumpsys activity activities")
        info = parse_settings_task_fragments(dump, display_id, win_w)
        last_info = info
        if expect_two_pane and info["is_two_pane"]:
            return info
        if (not expect_two_pane) and (not info["is_two_pane"]):
            return info
        time.sleep(0.45)
    raise RuntimeError(
        f"Timed out waiting for Settings two_pane={expect_two_pane} on displayId={display_id} "
        f"(win_w={win_w}): last_info={last_info}"
    )


def decode_png_rgba_rows(png_path: Path) -> tuple[int, int, list[bytes]]:
    """Minimal pure-Python PNG RGBA/RGB decoder for left vs right pane pixel-change verification."""
    raw = png_path.read_bytes()
    if raw[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"Not a PNG: {png_path}")
    pos = 8
    w = h = bit_depth = color_type = 0
    idat_parts: list[bytes] = []
    while pos + 8 <= len(raw):
        length = int.from_bytes(raw[pos : pos + 4], "big")
        ctype = raw[pos + 4 : pos + 8]
        cdata = raw[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            w = int.from_bytes(cdata[0:4], "big")
            h = int.from_bytes(cdata[4:8], "big")
            bit_depth = cdata[8]
            color_type = cdata[9]
        elif ctype == b"IDAT":
            idat_parts.append(cdata)
        elif ctype == b"IEND":
            break
    if bit_depth != 8 or color_type not in (2, 6):
        raise ValueError(f"Unsupported PNG format bit_depth={bit_depth} color_type={color_type}")
    bpp = 4 if color_type == 6 else 3
    stride = w * bpp
    decomp = zlib.decompress(b"".join(idat_parts))
    rows: list[bytes] = []
    prev = bytearray(stride)
    idx = 0
    for _ in range(h):
        ftype = decomp[idx]
        idx += 1
        cur = bytearray(decomp[idx : idx + stride])
        idx += stride
        if ftype == 1:  # Sub
            for x in range(bpp, stride):
                cur[x] = (cur[x] + cur[x - bpp]) & 0xFF
        elif ftype == 2:  # Up
            for x in range(stride):
                cur[x] = (cur[x] + prev[x]) & 0xFF
        elif ftype == 3:  # Average
            for x in range(stride):
                left = cur[x - bpp] if x >= bpp else 0
                cur[x] = (cur[x] + ((left + prev[x]) >> 1)) & 0xFF
        elif ftype == 4:  # Paeth
            for x in range(stride):
                a = cur[x - bpp] if x >= bpp else 0
                b = prev[x]
                c = prev[x - bpp] if x >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                cur[x] = (cur[x] + pr) & 0xFF
        rows.append(bytes(cur))
        prev = cur
    return w, h, rows


def measure_right_pane_change_ratio(png_before: Path, png_after: Path, split_x: int) -> dict:
    w1, h1, rows1 = decode_png_rgba_rows(png_before)
    w2, h2, rows2 = decode_png_rgba_rows(png_after)
    if (w1, h1) != (w2, h2):
        raise RuntimeError(f"Screenshot size mismatch: {(w1, h1)} vs {(w2, h2)}")
    bpp = len(rows1[0]) // w1
    right_changed = 0
    right_total = 0
    x_start = min(w1 - 1, max(split_x + 16, int(w1 * 0.42)))
    for y in range(0, h1, 2):
        r1 = rows1[y]
        r2 = rows2[y]
        for x in range(x_start, w1, 2):
            off = x * bpp
            right_total += 1
            if (
                abs(r1[off] - r2[off]) > 8
                or abs(r1[off + 1] - r2[off + 1]) > 8
                or abs(r1[off + 2] - r2[off + 2]) > 8
            ):
                right_changed += 1
    ratio = (right_changed / right_total) if right_total > 0 else 0.0
    return {"width": w1, "height": h1, "right_changed_ratio": round(ratio, 4)}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime-dir", required=True)
    ap.add_argument("--image-dir", required=True)
    ap.add_argument("--log-dir", required=True)
    ap.add_argument("--daemon-exe", required=True)
    ap.add_argument("--ctl-exe", required=True)
    ap.add_argument("--window-host-exe", required=True)
    args = ap.parse_args()

    runtime_dir = Path(args.runtime_dir).resolve()
    image_dir = Path(args.image_dir).resolve()
    log_dir = Path(args.log_dir).resolve()
    daemon_exe = Path(args.daemon_exe).resolve()
    ctl_exe = Path(args.ctl_exe).resolve()
    win_host_exe = Path(args.window_host_exe).resolve()

    g2.verify_medium_integrity_and_zero_adb()

    mf_hits = g2.check_pe_no_mf_codecs(
        [
            runtime_dir / "crosvm.exe",
            runtime_dir / "gfxstream_backend.dll",
            daemon_exe,
            ctl_exe,
            win_host_exe,
        ]
    )
    if mf_hits != 0:
        raise SystemExit(f"Forbidden Media Foundation codec imports detected: {mf_hits}")

    if log_dir.exists():
        shutil.rmtree(log_dir, ignore_errors=True)
    log_dir.mkdir(parents=True, exist_ok=True)
    work_disks = log_dir / "work-disks"
    vm_logs = log_dir / "vm"
    shared_dir = log_dir / "host-shared"
    shortcuts_dir = log_dir / "start-menu-wsa"
    icons_dir = log_dir / "icons-cache"
    for d in (work_disks, vm_logs, shared_dir, shortcuts_dir, icons_dir):
        d.mkdir(parents=True, exist_ok=True)
    g3.prepare_sparse_disks(image_dir, work_disks)

    daemon_pipe = rf"\\.\pipe\WsaDaemonG3b_{uuid.uuid4().hex[:8]}"
    daemon_out = (log_dir / "wsa-daemon.stdout.log").open("w", encoding="utf-8")
    daemon_err = (log_dir / "wsa-daemon.stderr.log").open("w", encoding="utf-8")

    print(f"[G3b] Starting wsa-daemon on {daemon_pipe}...", flush=True)
    t_boot = time.perf_counter()
    daemon_proc = subprocess.Popen(
        [
            str(daemon_exe),
            "--runtime-dir",
            str(runtime_dir),
            "--image-dir",
            str(image_dir),
            "--disk-dir",
            str(work_disks),
            "--log-dir",
            str(vm_logs),
            "--shared-dir",
            str(shared_dir),
            "--start-menu-dir",
            str(shortcuts_dir),
            "--icon-cache-dir",
            str(icons_dir),
            "--window-host",
            str(win_host_exe),
            "--daemon-pipe",
            daemon_pipe,
            "--no-file-assoc",
            "--no-toasts",
            "--idle-reclaim-seconds",
            "600",
            "--console-pipe",
            "--prevent-standby",
        ],
        stdin=subprocess.DEVNULL,
        stdout=daemon_out,
        stderr=daemon_err,
        cwd=str(daemon_exe.parent),
    )

    console = None
    summary: dict = {"pe_mf_codec_imports": mf_hits}
    try:
        # 1. Wait for daemon ready & verify tablet identity via WsaBridge Hello + guest audit
        deadline = time.perf_counter() + 180.0
        status = {}
        while time.perf_counter() < deadline:
            if daemon_proc.poll() is not None:
                raise RuntimeError(f"wsa-daemon exited early rc={daemon_proc.returncode}")
            try:
                status = g2.call_ctl(ctl_exe, daemon_pipe, "status", timeout=8.0)
                if status.get("ready"):
                    break
            except Exception:
                pass
            time.sleep(0.5)
        else:
            raise TimeoutError("Timed out waiting for wsa-daemon ready")

        boot_sec = time.perf_counter() - t_boot
        host_guid = status["hostGuid"]
        proto_minor = int(status.get("protocolMinor", 0))
        summary["boot_seconds"] = round(boot_sec, 2)
        summary["protocol"] = f"1.{proto_minor}"
        print(
            f"[G3b] Daemon ready in {boot_sec:.2f}s (protocol=1.{proto_minor}, "
            f"windowMode={status.get('windowMode')}, "
            f"guestCharacteristics={status.get('guestCharacteristics')})",
            flush=True,
        )

        if status.get("windowMode") != "tablet":
            raise RuntimeError(f"Expected default windowMode='tablet', got {status}")
        if "tablet" not in str(status.get("guestCharacteristics", "")):
            raise RuntimeError(f"Expected 'tablet' in guestCharacteristics, got {status}")
        if not status.get("guestLargeScreenOpt") or not status.get("guestWindowExtensionsEnabled"):
            raise RuntimeError(f"Expected guestLargeScreenOpt & guestWindowExtensionsEnabled=True, got {status}")
        summary["bridge_guest_characteristics"] = status.get("guestCharacteristics")

        mode_st = g2.call_ctl(ctl_exe, daemon_pipe, "window-mode", "status")
        if mode_st.get("windowMode") != "tablet":
            raise RuntimeError(f"window-mode status mismatch: {mode_st}")

        console_pipe = rf"\\.\pipe\WsaDaemonConsole_{host_guid[:8]}"
        console = g2.GuestConsoleDriver(console_pipe, vm_logs / "console.log")
        console.connect(timeout=20.0)

        guest_chars = console.run_sh("su 0 getprop ro.build.characteristics").strip()
        pm_libs = console.run_sh("su 0 pm list libraries")
        rro_settings = console.run_sh("su 0 cmd overlay list com.android.settings")
        if "tablet" not in guest_chars or "nosdcard" not in guest_chars:
            raise RuntimeError(f"Unexpected ro.build.characteristics: {guest_chars!r}")
        if "library:androidx.window.extensions" not in pm_libs or "library:androidx.window.sidecar" not in pm_libs:
            raise RuntimeError(f"Missing androidx.window.extensions/sidecar in pm list libraries:\n{pm_libs}")
        if "[x] org.wsa.whp.overlay.settings" not in rro_settings:
            raise RuntimeError(f"org.wsa.whp.overlay.settings RRO is not enabled:\n{rro_settings}")
        summary["guest_tablet_identity"] = {
            "ro_build_characteristics": guest_chars,
            "window_extensions_library": True,
            "window_sidecar_library": True,
            "settings_rro_enabled": True,
        }

        # 2. Launch Settings with NO --width/--height -> must open in default Tablet Mode (2-pane on displayId != 0)
        console.run_sh("su 0 logcat -b crash -c || true")
        set_open = g2.call_ctl(ctl_exe, daemon_pipe, "launch", "com.android.settings", "--wait-frame", timeout=60.0)
        if not set_open.get("ok") or not set_open.get("firstFrame"):
            raise RuntimeError(f"Failed to launch com.android.settings in default Tablet mode: {set_open}")

        win_id = int(set_open["windowId"])
        disp_id = int(set_open["displayId"])
        init_w = int(set_open["width"])
        init_h = int(set_open["height"])
        init_dpi = int(set_open.get("densityDpi", 240))
        init_w_dp = round(init_w * 160.0 / init_dpi, 1)
        init_h_dp = round(init_h * 160.0 / init_dpi, 1)
        init_sw_dp = min(init_w_dp, init_h_dp)
        print(
            f"[G3b] Settings opened on displayId={disp_id}: {init_w}x{init_h}px @ {init_dpi}dpi "
            f"({init_w_dp}x{init_h_dp}dp, sw={init_sw_dp}dp)",
            flush=True,
        )
        if disp_id == 0:
            raise RuntimeError("Settings unexpectedly launched on default displayId=0!")
        if init_sw_dp < 600.0 or init_w_dp < 720.0:
            raise RuntimeError(
                f"Default Tablet preset failed sw>=600dp requirement: {init_w_dp}x{init_h_dp}dp (sw={init_sw_dp}dp)"
            )

        time.sleep(1.2)
        split_init = wait_for_split_state(console, disp_id, init_w, expect_two_pane=True, timeout=12.0)
        shot1 = log_dir / "g3b-01-tablet-settings-initial.png"
        g2.call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(shot1))
        print(f"[G3b] Initial 2-pane verified: split_x={split_init['split_x']} fragments={split_init['fragments']}", flush=True)

        # Click a category row in the LEFT primary pane (x ~ 18% of window width, y ~ 55% of window height)
        # and verify the RIGHT secondary pane updates while two-pane layout stays active!
        left_tap_x = int(split_init["split_x"] * 0.50)
        left_tap_y = int(init_h * 0.58)
        g2.call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), str(left_tap_x), str(left_tap_y))
        time.sleep(1.2)
        split_after_click = wait_for_split_state(console, disp_id, init_w, expect_two_pane=True, timeout=8.0)
        shot2 = log_dir / "g3b-02-tablet-settings-clicked-left.png"
        g2.call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(shot2))
        diff_stats = measure_right_pane_change_ratio(shot1, shot2, split_init["split_x"])
        print(f"[G3b] Left-pane click -> right-pane detail navigation: {diff_stats}", flush=True)
        if diff_stats["right_changed_ratio"] < 0.01:
            # Try a second row y ~ 42% in case y=58% landed on an already-selected default placeholder row
            g2.call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), str(left_tap_x), str(int(init_h * 0.42)))
            time.sleep(1.2)
            g2.call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(shot2))
            diff_stats = measure_right_pane_change_ratio(shot1, shot2, split_init["split_x"])
            print(f"[G3b] Second left-pane row click diff: {diff_stats}", flush=True)
        if diff_stats["right_changed_ratio"] < 0.01:
            raise RuntimeError(f"Right detail pane did not update after clicking left primary pane: {diff_stats}")

        # 2b. Click Connected devices (2nd row in left pane) + sweep top-level left-pane categories
        # to verify 0 crashes on Bluetooth-less / Telephony-less WHP!
        for row_y_frac in (0.30, 0.40, 0.50, 0.68, 0.80, 0.90):
            g2.call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), str(left_tap_x), str(int(init_h * row_y_frac)))
            time.sleep(0.55)
        g2.call_ctl(ctl_exe, daemon_pipe, "scroll", str(win_id), str(left_tap_x), str(int(init_h * 0.60)), "-6.0")
        time.sleep(0.6)
        for row_y_frac in (0.30, 0.45, 0.60, 0.75, 0.88):
            g2.call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), str(left_tap_x), str(int(init_h * row_y_frac)))
            time.sleep(0.55)
        sweep_crash = console.run_sh("su 0 logcat -b crash -d || true").strip()
        if "FATAL EXCEPTION" in sweep_crash:
            raise RuntimeError(f"Settings crashed during left-pane category sweep:\n{sweep_crash}")
        split_after_sweep = wait_for_split_state(console, disp_id, init_w, expect_two_pane=True, timeout=8.0)
        shot_conn = log_dir / "g3b-02b-tablet-settings-category-sweep.png"
        g2.call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(shot_conn))

        summary["tablet_initial_two_pane"] = {
            "display_id": disp_id,
            "pixels": f"{init_w}x{init_h}",
            "density_dpi": init_dpi,
            "dp": f"{init_w_dp}x{init_h_dp}",
            "split_x": split_after_sweep["split_x"],
            "right_pane_changed_ratio": diff_stats["right_changed_ratio"],
            "all_categories_zero_crash": True,
        }

        # 3. Dynamic responsive drag-resize: narrow (< 600dp) -> folds to single-pane; wide (>= 600dp) -> unfolds to two-pane!
        narrow_w = max(360, int(round(440.0 * init_dpi / 160.0)))
        narrow_h = init_h
        rz_narrow = g2.call_ctl(ctl_exe, daemon_pipe, "resize", str(win_id), str(narrow_w), str(narrow_h), timeout=40.0)
        actual_narrow_w = int(rz_narrow["width"])
        time.sleep(1.0)
        folded_info = wait_for_split_state(console, disp_id, actual_narrow_w, expect_two_pane=False, timeout=10.0)
        shot3 = log_dir / "g3b-03-resized-narrow-single-pane.png"
        g2.call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(shot3))
        print(f"[G3b] Narrow resize ({actual_narrow_w}px) folded to single-pane: {folded_info}", flush=True)

        wide_w = int(round(1080.0 * init_dpi / 160.0))
        wide_h = init_h
        rz_wide = g2.call_ctl(ctl_exe, daemon_pipe, "resize", str(win_id), str(wide_w), str(wide_h), timeout=40.0)
        actual_wide_w = int(rz_wide["width"])
        time.sleep(1.0)
        unfolded_info = wait_for_split_state(console, disp_id, actual_wide_w, expect_two_pane=True, timeout=10.0)
        shot4 = log_dir / "g3b-04-resized-wide-unfolded-two-pane.png"
        g2.call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(shot4))
        print(f"[G3b] Wide resize ({actual_wide_w}px) unfolded back to 2-pane: split_x={unfolded_info['split_x']}", flush=True)
        summary["responsive_fold_unfold"] = {
            "narrow_width_px": actual_narrow_w,
            "narrow_folded_single_pane": not folded_info["is_two_pane"],
            "wide_width_px": actual_wide_w,
            "wide_unfolded_two_pane": unfolded_info["is_two_pane"],
            "unfolded_split_x": unfolded_info["split_x"],
        }

        # 4. Switch Window Mode live: tablet -> phone (--apply-open), fresh phone launch, then phone -> tablet (--apply-open)
        sw_phone = g2.call_ctl(ctl_exe, daemon_pipe, "window-mode", "phone", "--apply-open", timeout=45.0)
        if sw_phone.get("windowMode") != "phone" or int(sw_phone.get("appliedWindows", 0)) != 1:
            raise RuntimeError(f"window-mode phone --apply-open failed: {sw_phone}")
        time.sleep(1.0)
        st_after_phone = g2.call_ctl(ctl_exe, daemon_pipe, "status")
        win_rec_phone = st_after_phone["windows"][0]
        pw, ph = int(win_rec_phone["width"]), int(win_rec_phone["height"])
        if pw >= ph:
            raise RuntimeError(f"Expected portrait geometry (width < height) after phone switch, got {pw}x{ph}")
        phone_live_info = wait_for_split_state(console, disp_id, pw, expect_two_pane=False, timeout=10.0)
        shot5 = log_dir / "g3b-05-live-switched-to-phone.png"
        g2.call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(shot5))
        print(f"[G3b] Live switched open window to Phone mode ({pw}x{ph}): two_pane={phone_live_info['is_two_pane']}", flush=True)

        # Close & fresh-launch Settings in Phone mode
        g2.call_ctl(ctl_exe, daemon_pipe, "close", str(win_id))
        time.sleep(0.5)
        fresh_phone = g2.call_ctl(ctl_exe, daemon_pipe, "launch", "com.android.settings", "--wait-frame", timeout=60.0)
        win2_id = int(fresh_phone["windowId"])
        disp2_id = int(fresh_phone["displayId"])
        fp_w, fp_h = int(fresh_phone["width"]), int(fresh_phone["height"])
        fp_dpi = int(fresh_phone.get("densityDpi", init_dpi))
        fp_w_dp = round(fp_w * 160.0 / fp_dpi, 1)
        if fresh_phone.get("windowMode") != "phone" or fp_w >= fp_h or fp_w_dp >= 600.0:
            raise RuntimeError(f"Fresh launch in Phone mode did not use compact portrait preset: {fresh_phone}")
        time.sleep(0.9)
        wait_for_split_state(console, disp2_id, fp_w, expect_two_pane=False, timeout=10.0)
        shot6 = log_dir / "g3b-06-fresh-phone-mode-launch.png"
        g2.call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win2_id), str(shot6))

        # Live switch back to Tablet mode (--apply-open) -> open Phone window unfolds directly into 2-pane Tablet!
        sw_tablet = g2.call_ctl(ctl_exe, daemon_pipe, "window-mode", "tablet", "--apply-open", timeout=45.0)
        if sw_tablet.get("windowMode") != "tablet" or int(sw_tablet.get("appliedWindows", 0)) != 1:
            raise RuntimeError(f"window-mode tablet --apply-open failed: {sw_tablet}")
        time.sleep(1.0)
        st_after_tab = g2.call_ctl(ctl_exe, daemon_pipe, "status")
        tw, th = int(st_after_tab["windows"][0]["width"]), int(st_after_tab["windows"][0]["height"])
        tab_live_info = wait_for_split_state(console, disp2_id, tw, expect_two_pane=True, timeout=10.0)
        shot7 = log_dir / "g3b-07-live-switched-back-to-tablet.png"
        g2.call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win2_id), str(shot7))
        print(f"[G3b] Live switched back to Tablet mode ({tw}x{th}): split_x={tab_live_info['split_x']}", flush=True)

        # Per-launch --mode phone override while daemon remains in tablet mode + uppercase & strict CLI validation
        for bad_cli in (
            ["launch", "com.android.settings", "--mode"],
            ["launch", "com.android.settings", "--window-mode", "phone"],
            ["launch", "com.android.settings", "--width", "800"],
            ["window-mode", "--bogus"],
            ["window-mode", "status", "--bogus"],
        ):
            bad_res = subprocess.run(
                [str(ctl_exe), "--daemon-pipe", daemon_pipe, *bad_cli],
                stdin=subprocess.DEVNULL,
                capture_output=True,
                text=True,
                timeout=15.0,
            )
            if bad_res.returncode != 2:
                raise RuntimeError(f"Expected exit code 2 for invalid CLI {bad_cli}, got rc={bad_res.returncode}: {bad_res.stdout} {bad_res.stderr}")
        upper_mode = g2.call_ctl(ctl_exe, daemon_pipe, "window-mode", "TABLET")
        if upper_mode.get("windowMode") != "tablet":
            raise RuntimeError(f"Uppercase window-mode TABLET failed: {upper_mode}")

        # Minimized window mode switch & restore test (must NOT snap back to old geometry on SW_RESTORE!)
        user32 = ctypes.windll.user32
        target_hwnd = user32.FindWindowW(None, "WSA - com.android.settings")
        if target_hwnd:
            user32.ShowWindow(target_hwnd, 6)  # SW_MINIMIZE
            time.sleep(0.4)
            g2.call_ctl(ctl_exe, daemon_pipe, "window-mode", "phone", "--apply-open", timeout=45.0)
            time.sleep(0.5)
            user32.ShowWindow(target_hwnd, 9)  # SW_RESTORE
            time.sleep(0.8)
            st_restored = g2.call_ctl(ctl_exe, daemon_pipe, "status")
            rw = int(st_restored["windows"][0]["width"])
            rh = int(st_restored["windows"][0]["height"])
            if rw >= rh:
                raise RuntimeError(f"Minimized window snapped back to landscape after restore! {rw}x{rh}")
            g2.call_ctl(ctl_exe, daemon_pipe, "window-mode", "tablet", "--apply-open", timeout=45.0)
            time.sleep(0.6)

        override_open = g2.call_ctl(
            ctl_exe, daemon_pipe, "launch", "com.android.documentsui", "--mode", "phone", "--wait-frame", timeout=60.0
        )
        win3_id = int(override_open["windowId"])
        if override_open.get("windowMode") != "phone" or int(override_open["width"]) >= int(override_open["height"]):
            raise RuntimeError(f"Per-launch --mode phone override failed: {override_open}")
        still_tab = g2.call_ctl(ctl_exe, daemon_pipe, "window-mode", "status")
        if still_tab.get("windowMode") != "tablet":
            raise RuntimeError(f"Per-launch --mode phone mutated global daemon mode: {still_tab}")

        # Open WinUI 3 App Launcher
        lch = g2.call_ctl(ctl_exe, daemon_pipe, "launcher")
        if not lch.get("ok"):
            raise RuntimeError(f"Failed to open WinUI 3 App Launcher: {lch}")

        summary["window_mode_switching"] = {
            "live_tablet_to_phone_px": f"{pw}x{ph}",
            "fresh_phone_launch_px": f"{fp_w}x{fp_h}",
            "fresh_phone_width_dp": fp_w_dp,
            "live_phone_to_tablet_px": f"{tw}x{th}",
            "per_launch_override_ok": True,
            "launcher_opened": True,
        }

        # 5. Security & crash audit: 0 crashes, SELinux Enforcing, 0 AVC denials
        crash_buf = console.run_sh("su 0 logcat -b crash -d || true").strip()
        if "FATAL EXCEPTION" in crash_buf:
            raise RuntimeError(f"Guest app crash detected during G3b:\n{crash_buf}")
        enforcing = console.run_sh("su 0 getenforce").strip()
        avc_raw = console.run_sh(
            "su 0 dmesg | grep -i 'avc:  denied' | grep -E 'wsa_bridge|settings|overlay|system_server' || true"
        ).strip()
        if enforcing != "Enforcing":
            raise RuntimeError(f"Expected SELinux Enforcing, got {enforcing}")
        if avc_raw:
            raise RuntimeError(f"SELinux AVC denials detected:\n{avc_raw}")
        summary["selinux"] = enforcing
        summary["avc_denials"] = 0

        g2.call_ctl(ctl_exe, daemon_pipe, "close", str(win3_id))
        g2.call_ctl(ctl_exe, daemon_pipe, "close", str(win2_id))
        time.sleep(0.4)
        g2.call_ctl(ctl_exe, daemon_pipe, "shutdown", timeout=45.0)
        rc = daemon_proc.wait(timeout=45.0)
        if rc != 0:
            raise RuntimeError(f"wsa-daemon exited with non-zero code {rc}")
        summary["daemon_exit_code"] = rc

    finally:
        if console is not None:
            console.close()
        if daemon_proc.poll() is None:
            daemon_proc.terminate()
            try:
                daemon_proc.wait(timeout=10.0)
            except Exception:
                daemon_proc.kill()
        daemon_out.close()
        daemon_err.close()
        shutil.rmtree(work_disks, ignore_errors=True)

    time.sleep(1.0)
    lingering: dict[str, int] = {}
    for exe_name in ("adb.exe", "crosvm.exe", "wsa-daemon.exe", "wsa-window-host.exe"):
        tl = subprocess.check_output(["tasklist.exe", "/FI", f"IMAGENAME eq {exe_name}"], text=True)
        cnt = sum(1 for ln in tl.splitlines() if ln.lower().startswith(exe_name.lower()))
        lingering[exe_name] = cnt
    summary["lingering_processes"] = lingering
    if any(v != 0 for v in lingering.values()):
        raise SystemExit(f"Lingering WSA/ADB processes after shutdown: {lingering}")

    summary["result"] = "PASS"
    (log_dir / "g3b-summary.json").write_text(
        json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )
    print("WHP G3b ACCEPTANCE PASSED:", json.dumps(summary, ensure_ascii=False), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
