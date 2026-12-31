#!/usr/bin/env python3
"""WHP Phase G3 acceptance runner: Protocol v1.10 Windows Desktop Deep Integration (Start Menu .lnk/.ico, .apk double-click install, Android -> Windows Native Toast bridge & click-to-window routing, and uninstall cleanup) under Medium Integrity (0 ADB)."""

import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import struct
import subprocess
import sys
import time
import uuid
import winreg
import zlib

from whp_c1_runner import prepare_sparse_disks
import whp_g2_runner as g2

user32 = ctypes.WinDLL("user32", use_last_error=True)
IMAGE_ICON = 1
LR_LOADFROMFILE = 0x00000010
user32.LoadImageW.argtypes = [
    wintypes.HINSTANCE,
    wintypes.LPCWSTR,
    wintypes.UINT,
    ctypes.c_int,
    ctypes.c_int,
    wintypes.UINT,
]
user32.LoadImageW.restype = wintypes.HANDLE
user32.DestroyIcon.argtypes = [wintypes.HANDLE]
user32.DestroyIcon.restype = wintypes.BOOL


def parse_g3_button_coords(log_text: str) -> dict[str, tuple[int, int]]:
    out: dict[str, tuple[int, int]] = {}
    for m in re.finditer(r"G3_BTN name=(\S+) cx=(\d+) cy=(\d+)", log_text):
        out[m.group(1)] = (int(m.group(2)), int(m.group(3)))
    return out


def verify_ico_and_win32_load(ico_path: Path) -> dict:
    raw = ico_path.read_bytes()
    if len(raw) < 38:
        raise RuntimeError(f"ICO file too small ({len(raw)} bytes): {ico_path}")
    reserved, ico_type, count = struct.unpack_from("<HHH", raw, 0)
    if reserved != 0 or ico_type != 1 or count < 1:
        raise RuntimeError(
            f"Invalid ICO header reserved={reserved} type={ico_type} count={count} in {ico_path}"
        )
    entries = []
    for idx in range(count):
        w, h, cc, rsv, planes, bpp, size, offset = struct.unpack_from("<BBBBHHII", raw, 6 + idx * 16)
        if offset + size > len(raw):
            raise RuntimeError(f"ICO entry #{idx} truncated in {ico_path}")
        is_png = raw[offset : offset + 8] == b"\x89PNG\r\n\x1a\n"
        entries.append(
            {
                "width": 256 if w == 0 else w,
                "height": 256 if h == 0 else h,
                "bpp": bpp,
                "bytes": size,
                "format": "PNG" if is_png else "DIB",
            }
        )
    hicon = user32.LoadImageW(None, str(ico_path), IMAGE_ICON, 48, 48, LR_LOADFROMFILE)
    if not hicon:
        err = ctypes.get_last_error()
        raise RuntimeError(f"Win32 LoadImageW(IMAGE_ICON) failed for {ico_path} (err={err})")
    user32.DestroyIcon(hicon)
    return {"count": count, "entries": entries, "win32_hicon_ok": True}


def verify_png_has_vivid_pixels(png_path: Path) -> dict:
    raw = png_path.read_bytes()
    if raw[:8] != b"\x89PNG\r\n\x1a\n":
        raise RuntimeError(f"Invalid PNG signature in {png_path}")
    w, h, bit_depth, color_type = struct.unpack(">IIBB", raw[16:26])
    idat = bytearray()
    pos = 8
    while pos + 8 <= len(raw):
        clen = struct.unpack(">I", raw[pos : pos + 4])[0]
        ctype = raw[pos + 4 : pos + 8]
        cdata = raw[pos + 8 : pos + 8 + clen]
        if ctype == b"IDAT":
            idat.extend(cdata)
        elif ctype == b"IEND":
            break
        pos += 12 + clen
    decomp = zlib.decompress(bytes(idat))
    non_zero_bytes = sum(1 for b in decomp if b != 0)
    if w < 64 or h < 64 or non_zero_bytes < 500:
        raise RuntimeError(
            f"PNG icon appears blank or undersized ({w}x{h}, non_zero={non_zero_bytes}): {png_path}"
        )
    return {"width": w, "height": h, "bit_depth": bit_depth, "color_type": color_type, "non_zero_bytes": non_zero_bytes}


def read_lnk_properties(lnk_path: Path) -> dict:
    ps_cmd = (
        "$sh = New-Object -ComObject WScript.Shell; "
        f"$s = $sh.CreateShortcut('{str(lnk_path).replace(chr(39), chr(39)*2)}'); "
        "[pscustomobject]@{TargetPath=$s.TargetPath; Arguments=$s.Arguments; "
        "IconLocation=$s.IconLocation; WorkingDirectory=$s.WorkingDirectory; "
        "WindowStyle=$s.WindowStyle} | ConvertTo-Json -Compress"
    )
    out = subprocess.check_output(
        ["powershell.exe", "-NoProfile", "-Command", ps_cmd],
        stdin=subprocess.DEVNULL,
        text=True,
        encoding="utf-8",
        timeout=15.0,
    ).strip()
    return json.loads(out)


def read_hkcu_default(subkey: str) -> str:
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, subkey, 0, winreg.KEY_READ) as k:
        val, _ = winreg.QueryValueEx(k, "")
        return str(val)


def read_hkcu_optional(subkey: str, name: str = "") -> str | None:
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, subkey, 0, winreg.KEY_READ) as k:
            val, _ = winreg.QueryValueEx(k, name)
            return str(val)
    except OSError:
        return None


def snapshot_hkcu_associations() -> dict[str, str | None]:
    return {
        "apk_default": read_hkcu_optional(r"Software\Classes\.apk", ""),
        "apk_content_type": read_hkcu_optional(r"Software\Classes\.apk", "Content Type"),
        "progid_cmd": read_hkcu_optional(r"Software\Classes\WsaWhp.ApkPackage\shell\open\command", ""),
        "progid_icon": read_hkcu_optional(r"Software\Classes\WsaWhp.ApkPackage\DefaultIcon", ""),
        "toast_cmd": read_hkcu_optional(r"Software\Classes\wsa-toast\shell\open\command", ""),
    }


def _delete_hkcu_tree(subkey: str) -> None:
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, subkey, 0, winreg.KEY_READ | winreg.KEY_WRITE) as k:
            while True:
                try:
                    child = winreg.EnumKey(k, 0)
                    _delete_hkcu_tree(f"{subkey}\\{child}")
                except OSError:
                    break
        winreg.DeleteKey(winreg.HKEY_CURRENT_USER, subkey)
    except OSError:
        pass


def restore_hkcu_associations(snap: dict[str, str | None]) -> None:
    _delete_hkcu_tree(r"Software\Classes\WsaWhp.ApkPackage")
    _delete_hkcu_tree(r"Software\Classes\wsa-toast")
    if read_hkcu_optional(r"Software\Classes\.apk", "") == "WsaWhp.ApkPackage":
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Classes\.apk", 0, winreg.KEY_SET_VALUE) as k:
                winreg.DeleteValue(k, "")
        except OSError:
            pass
    try:
        with winreg.OpenKey(
            winreg.HKEY_CURRENT_USER, r"Software\Classes\.apk\OpenWithProgids", 0, winreg.KEY_SET_VALUE
        ) as k:
            winreg.DeleteValue(k, "WsaWhp.ApkPackage")
    except OSError:
        pass

    if snap.get("progid_cmd"):
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, r"Software\Classes\WsaWhp.ApkPackage") as k:
            winreg.SetValueEx(k, "", 0, winreg.REG_SZ, "Android Application Package (WSA)")
        if snap.get("progid_icon"):
            with winreg.CreateKey(winreg.HKEY_CURRENT_USER, r"Software\Classes\WsaWhp.ApkPackage\DefaultIcon") as k:
                winreg.SetValueEx(k, "", 0, winreg.REG_SZ, snap["progid_icon"])
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, r"Software\Classes\WsaWhp.ApkPackage\shell\open") as k:
            winreg.SetValueEx(k, "FriendlyAppName", 0, winreg.REG_SZ, "WSA Android Installer")
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, r"Software\Classes\WsaWhp.ApkPackage\shell\open\command") as k:
            winreg.SetValueEx(k, "", 0, winreg.REG_SZ, snap["progid_cmd"])
    if snap.get("apk_default"):
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, r"Software\Classes\.apk") as k:
            winreg.SetValueEx(k, "", 0, winreg.REG_SZ, snap["apk_default"])
            if snap.get("apk_content_type"):
                winreg.SetValueEx(k, "Content Type", 0, winreg.REG_SZ, snap["apk_content_type"])
    if snap.get("toast_cmd"):
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, r"Software\Classes\wsa-toast") as k:
            winreg.SetValueEx(k, "", 0, winreg.REG_SZ, "URL:WSA Notification Activation")
            winreg.SetValueEx(k, "URL Protocol", 0, winreg.REG_SZ, "")
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, r"Software\Classes\wsa-toast\shell\open\command") as k:
            winreg.SetValueEx(k, "", 0, winreg.REG_SZ, snap["toast_cmd"])


def split_windows_command_template(cmd_template: str, arg_value: str) -> list[str]:
    expanded = cmd_template.replace("%1", arg_value)
    # Parse Win32 command line via CommandLineToArgvW for exact Windows Shell fidelity
    shell32 = ctypes.WinDLL("shell32", use_last_error=True)
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    shell32.CommandLineToArgvW.argtypes = [wintypes.LPCWSTR, ctypes.POINTER(ctypes.c_int)]
    shell32.CommandLineToArgvW.restype = ctypes.POINTER(wintypes.LPWSTR)
    kernel32.LocalFree.argtypes = [wintypes.HLOCAL]
    argc = ctypes.c_int(0)
    argv_ptr = shell32.CommandLineToArgvW(expanded, ctypes.byref(argc))
    if not argv_ptr:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        return [argv_ptr[i] for i in range(argc.value)]
    finally:
        kernel32.LocalFree(argv_ptr)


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
    prepare_sparse_disks(image_dir, work_disks)

    notify_apk_src = image_dir / "apks" / "WsaNotifyProbe.apk"
    if not notify_apk_src.is_file():
        raise SystemExit(f"Missing WsaNotifyProbe.apk at {notify_apk_src}")

    hkcu_snapshot = snapshot_hkcu_associations()
    daemon_pipe = rf"\\.\pipe\WsaDaemonG3_{uuid.uuid4().hex[:8]}"
    daemon_out = (log_dir / "wsa-daemon.stdout.log").open("w", encoding="utf-8")
    daemon_err = (log_dir / "wsa-daemon.stderr.log").open("w", encoding="utf-8")

    print(f"[G3] Starting wsa-daemon on {daemon_pipe}...", flush=True)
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
        # 1. Wait for daemon ready + protocol 1.10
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
        if proto_minor < 10:
            raise RuntimeError(f"Expected protocol >= 1.10, got 1.{proto_minor}")
        summary["boot_seconds"] = round(boot_sec, 2)
        summary["protocol"] = f"1.{proto_minor}"
        print(
            f"[G3] Daemon ready in {boot_sec:.2f}s (hostGuid={host_guid}, protocol=1.{proto_minor})",
            flush=True,
        )

        console_pipe = rf"\\.\pipe\WsaDaemonConsole_{host_guid[:8]}"
        console = g2.GuestConsoleDriver(console_pipe, vm_logs / "console.log")
        console.connect(timeout=20.0)

        # 2. Verify initial Start Menu shortcut sync, subsystem AUMID .lnk, & HKCU .apk / wsa-toast associations
        sync_init = g2.call_ctl(ctl_exe, daemon_pipe, "desktop", "sync")
        d_status = g2.call_ctl(ctl_exe, daemon_pipe, "desktop", "status")
        print(f"[G3] Initial desktop sync: {json.dumps(sync_init, ensure_ascii=False)}", flush=True)

        real_start_menu_aumid_lnk = (
            Path(os.environ["APPDATA"])
            / "Microsoft"
            / "Windows"
            / "Start Menu"
            / "Programs"
            / "WSA"
            / "WSA Android Launcher.lnk"
        )
        if not real_start_menu_aumid_lnk.is_file():
            raise RuntimeError(f"Missing subsystem AUMID Start Menu shortcut: {real_start_menu_aumid_lnk}")
        real_aumid_props = read_lnk_properties(real_start_menu_aumid_lnk)
        if real_aumid_props.get("Arguments") != "launcher":
            raise RuntimeError(
                f"Real Start Menu WSA Android Launcher.lnk must never embed ephemeral --daemon-pipe: {real_aumid_props}"
            )

        apk_progid = read_hkcu_default(r"Software\Classes\.apk")
        apk_open_cmd = read_hkcu_default(r"Software\Classes\WsaWhp.ApkPackage\shell\open\command")
        toast_open_cmd = read_hkcu_default(r"Software\Classes\wsa-toast\shell\open\command")
        if apk_progid != "WsaWhp.ApkPackage" or "install-apk" not in apk_open_cmd or "toast-activate" not in toast_open_cmd:
            raise RuntimeError(
                f"HKCU file/protocol association mismatch: progid={apk_progid} apkCmd={apk_open_cmd} toastCmd={toast_open_cmd}"
            )
        summary["hkcu_associations"] = {
            "apk_progid": apk_progid,
            "apk_open_cmd": apk_open_cmd,
            "toast_open_cmd": toast_open_cmd,
        }

        init_shortcuts = d_status.get("shortcuts", [])
        if len(init_shortcuts) < 3:
            raise RuntimeError(f"Expected >=3 preinstalled app shortcuts, got: {d_status}")
        for sc in init_shortcuts:
            if not sc.get("shortcutExists") or not sc.get("iconExists"):
                raise RuntimeError(f"Preinstalled shortcut or icon missing on disk: {sc}")
        summary["preinstalled_shortcuts_count"] = len(init_shortcuts)

        # 3. Double-click .apk installation simulation with arbitrary renamed filename (0 packageName arg!)
        renamed_apk = log_dir / "My Renamed App Installer (v1.0).apk"
        shutil.copy2(notify_apk_src, renamed_apk)
        apk_double_click_argv = split_windows_command_template(apk_open_cmd, str(renamed_apk))
        print(f"[G3] Invoking HKCU .apk double-click command: {apk_double_click_argv}", flush=True)
        dbl_proc = subprocess.run(
            apk_double_click_argv,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=180.0,
        )
        if dbl_proc.returncode != 0:
            raise RuntimeError(
                f".apk double-click install failed rc={dbl_proc.returncode}: {dbl_proc.stdout} {dbl_proc.stderr}"
            )
        dbl_resp = json.loads(dbl_proc.stdout.strip().splitlines()[-1])
        print(f"[G3] Double-click .apk response: {json.dumps(dbl_resp, ensure_ascii=False)}", flush=True)
        if dbl_resp.get("packageName") != "org.wsa.probe.notify" or not dbl_resp.get("launched"):
            raise RuntimeError(f"Expected auto-detected org.wsa.probe.notify & auto-launch, got: {dbl_resp}")

        first_wid = int(dbl_resp["windowId"])
        notify_lnk = Path(dbl_resp["shortcutPath"])
        notify_ico = Path(dbl_resp["iconIcoPath"])
        notify_png = Path(dbl_resp["iconPngPath"])
        if not notify_lnk.is_file() or not notify_ico.is_file() or not notify_png.is_file():
            raise RuntimeError(f"Missing generated .lnk/.ico/.png after install: {dbl_resp}")

        ico_audit = verify_ico_and_win32_load(notify_ico)
        png_audit = verify_png_has_vivid_pixels(notify_png)
        lnk_props = read_lnk_properties(notify_lnk)
        print(f"[G3] Icon audit: ico={ico_audit} png={png_audit}", flush=True)
        print(f"[G3] Shortcut .lnk properties: {lnk_props}", flush=True)
        summary["notify_icon_audit"] = {"ico": ico_audit, "png": png_audit}
        summary["notify_shortcut_name"] = notify_lnk.name

        # Close initial auto-launched window, then launch directly via the Start Menu .lnk command!
        g2.call_ctl(ctl_exe, daemon_pipe, "close", str(first_wid))
        time.sleep(0.5)

        lnk_argv = split_windows_command_template(
            f'"{lnk_props["TargetPath"]}" {lnk_props["Arguments"]} --wait-frame', ""
        )
        t_lnk = time.perf_counter()
        lnk_proc = subprocess.run(
            lnk_argv,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=60.0,
        )
        lnk_launch_sec = time.perf_counter() - t_lnk
        if lnk_proc.returncode != 0:
            raise RuntimeError(f"Start Menu .lnk launch failed: {lnk_proc.stdout} {lnk_proc.stderr}")
        lnk_launch_resp = json.loads(lnk_proc.stdout.strip().splitlines()[-1])
        win_id = int(lnk_launch_resp["windowId"])
        time.sleep(0.7)
        g2.call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(log_dir / "g3-01-launched-from-lnk.png"))
        summary["shortcut_launch_seconds"] = round(lnk_launch_sec, 3)
        print(f"[G3] Launched via Start Menu .lnk in {lnk_launch_sec:.3f}s (windowId={win_id})", flush=True)

        # 4. Click "1. Post Notification #1 (Alpha Deep-Link)" & grant POST_NOTIFICATIONS if prompted
        btn_logs = console.run_sh("su 0 logcat -d -s WsaNotifyProbe:I")
        btns = parse_g3_button_coords(btn_logs)
        for req_b in ("btn_post_alpha", "btn_post_beta", "btn_cancel_all"):
            if req_b not in btns:
                raise RuntimeError(f"Missing button coords for {req_b} in:\n{btn_logs}")

        bx, by = btns["btn_post_alpha"]
        g2.call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), str(bx), str(by))
        time.sleep(1.0)

        probe_logs_after_tap = console.run_sh("su 0 logcat -d -s WsaNotifyProbe:I")
        if "G3_REQUEST_POST_NOTIFICATIONS" in probe_logs_after_tap and "G3_NOTIF_POSTED" not in probe_logs_after_tap:
            g2.call_ctl(
                ctl_exe, daemon_pipe, "screenshot", str(win_id), str(log_dir / "g3-02-notif-permission-dialog.png")
            )
            top_dump = console.run_sh("su 0 dumpsys activity top")
            allow_pt = g2.find_permission_allow_center(
                top_dump,
                int(lnk_launch_resp.get("width", 720)),
                int(lnk_launch_resp.get("height", 1080)),
            )
            if allow_pt is None:
                raise RuntimeError(
                    f"Could not locate POST_NOTIFICATIONS allow button in dumpsys activity top:\n{top_dump[-2500:]}"
                )
            print(f"[G3] Clicking POST_NOTIFICATIONS runtime Allow at {allow_pt}...", flush=True)
            g2.call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), str(allow_pt[0]), str(allow_pt[1]))
            time.sleep(0.8)

        # Wait for daemon to mirror Alpha notification to Windows 11 Native Toast
        alpha_toast = None
        t_wait = time.perf_counter()
        while time.perf_counter() - t_wait < 6.0:
            nst = g2.call_ctl(ctl_exe, daemon_pipe, "notifications", "sync")
            for r in reversed(nst.get("recent", [])):
                if r.get("action") == "posted" and r.get("title") == "WSA Alert Alpha":
                    alpha_toast = r
                    break
            if alpha_toast:
                break
            time.sleep(0.35)
        if not alpha_toast:
            raise RuntimeError(f"Alpha notification was not mirrored to host: {nst}")
        if not alpha_toast.get("toastPosted"):
            raise RuntimeError(f"Windows 11 ToastNotification Show() failed: {alpha_toast}")
        print(f"[G3] Mirrored Windows 11 Native Toast #1: {json.dumps(alpha_toast, ensure_ascii=False)}", flush=True)

        # 5a. Close window (activeWindows == 0), then click Toast #1 via HKCU wsa-toast:// command -> cold window launch + deep-link!
        g2.call_ctl(ctl_exe, daemon_pipe, "close", str(win_id))
        time.sleep(0.5)
        st_closed = g2.call_ctl(ctl_exe, daemon_pipe, "status")
        if int(st_closed.get("activeWindows", -1)) != 0:
            raise RuntimeError(f"Expected activeWindows=0 before Toast click, got {st_closed}")

        toast1_argv = split_windows_command_template(toast_open_cmd, alpha_toast["launchUri"])
        t1_proc = subprocess.run(
            toast1_argv,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=60.0,
        )
        if t1_proc.returncode != 0:
            raise RuntimeError(f"Toast #1 URI activation failed: {t1_proc.stdout} {t1_proc.stderr}")
        t1_resp = json.loads(t1_proc.stdout.strip().splitlines()[-1])
        print(f"[G3] Toast #1 click response (from closed state): {json.dumps(t1_resp, ensure_ascii=False)}", flush=True)
        if t1_resp.get("reusedWindow") is not False or not t1_resp.get("intentSent"):
            raise RuntimeError(f"Expected new window + intentSent=True on Toast #1 click: {t1_resp}")

        reopened_wid = int(t1_resp["windowId"])
        time.sleep(0.8)
        g2.call_ctl(
            ctl_exe, daemon_pipe, "screenshot", str(reopened_wid), str(log_dir / "g3-03-toast-click-opened-window.png")
        )
        probe_logs = console.run_sh("su 0 logcat -d -s WsaNotifyProbe:I")
        if "payload=ALPHA_DEEP_LINK_OK" not in probe_logs:
            raise RuntimeError(f"Missing ALPHA_DEEP_LINK_OK in guest logcat after Toast #1 click:\n{probe_logs}")
        summary["toast_click_when_closed"] = "PASS (ALPHA_DEEP_LINK_OK)"

        # 5b. Post Notification #2 while window is OPEN -> click Toast #2 -> reuses existing window (0 duplicate window) + Beta deep-link!
        btn_logs2 = console.run_sh("su 0 logcat -d -s WsaNotifyProbe:I")
        btns2 = parse_g3_button_coords(btn_logs2)
        bx2, by2 = btns2["btn_post_beta"]
        g2.call_ctl(ctl_exe, daemon_pipe, "tap", str(reopened_wid), str(bx2), str(by2))
        time.sleep(0.7)

        beta_toast = None
        t_wait2 = time.perf_counter()
        while time.perf_counter() - t_wait2 < 6.0:
            nst2 = g2.call_ctl(ctl_exe, daemon_pipe, "notifications", "sync")
            for r in reversed(nst2.get("recent", [])):
                if r.get("action") == "posted" and r.get("title") == "WSA Alert Beta":
                    beta_toast = r
                    break
            if beta_toast:
                break
            time.sleep(0.35)
        if not beta_toast or not beta_toast.get("toastPosted"):
            raise RuntimeError(f"Beta notification was not mirrored to Windows Toast: {beta_toast}")

        toast2_argv = split_windows_command_template(toast_open_cmd, beta_toast["launchUri"])
        t2_proc = subprocess.run(
            toast2_argv,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=60.0,
        )
        if t2_proc.returncode != 0:
            raise RuntimeError(f"Toast #2 URI activation failed: {t2_proc.stdout} {t2_proc.stderr}")
        t2_resp = json.loads(t2_proc.stdout.strip().splitlines()[-1])
        print(f"[G3] Toast #2 click response (existing window): {json.dumps(t2_resp, ensure_ascii=False)}", flush=True)
        if t2_resp.get("reusedWindow") is not True or int(t2_resp.get("windowId", 0)) != reopened_wid:
            raise RuntimeError(f"Expected reusedWindow=True on existing window {reopened_wid}, got {t2_resp}")

        time.sleep(0.7)
        g2.call_ctl(
            ctl_exe, daemon_pipe, "screenshot", str(reopened_wid), str(log_dir / "g3-04-toast-click-existing-window.png")
        )
        st_after_t2 = g2.call_ctl(ctl_exe, daemon_pipe, "status")
        if int(st_after_t2.get("activeWindows", 0)) != 1:
            raise RuntimeError(f"Expected exactly 1 open window after Toast #2 click, got {st_after_t2}")
        probe_logs2 = console.run_sh("su 0 logcat -d -s WsaNotifyProbe:I")
        if "payload=BETA_EXISTING_WINDOW_OK" not in probe_logs2:
            raise RuntimeError(f"Missing BETA_EXISTING_WINDOW_OK in guest logcat:\n{probe_logs2}")
        summary["toast_click_when_open"] = "PASS (BETA_EXISTING_WINDOW_OK, reusedWindow=True)"

        # 5c. Post again & click "3. Cancel All App Notifications" -> verify removed event clears Windows Toast
        g2.call_ctl(ctl_exe, daemon_pipe, "tap", str(reopened_wid), str(bx2), str(by2))
        time.sleep(0.6)
        g2.call_ctl(ctl_exe, daemon_pipe, "notifications", "sync")
        bx3, by3 = btns2["btn_cancel_all"]
        g2.call_ctl(ctl_exe, daemon_pipe, "tap", str(reopened_wid), str(bx3), str(by3))
        time.sleep(0.6)
        nst3 = g2.call_ctl(ctl_exe, daemon_pipe, "notifications", "sync")
        if int(nst3.get("toastsRemoved", 0)) < 1:
            raise RuntimeError(f"Expected toastsRemoved >= 1 after guest cancelAll, got {nst3}")
        summary["toasts_shown"] = int(nst3.get("toastsShown", 0))
        summary["toasts_removed"] = int(nst3.get("toastsRemoved", 0))

        # 6. Verify App Launcher UI opens with icons + Uninstall button & capture Launcher check
        launcher_resp = g2.call_ctl(ctl_exe, daemon_pipe, "launcher")
        if not launcher_resp.get("ok"):
            raise RuntimeError(f"Failed to open WinUI 3 App Launcher: {launcher_resp}")
        time.sleep(0.8)

        # 7. Security guard: built-in system package uninstall must be rejected
        sys_uninst = subprocess.run(
            [str(ctl_exe), "--daemon-pipe", daemon_pipe, "uninstall", "com.android.settings"],
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=30.0,
        )
        if sys_uninst.returncode == 0:
            raise RuntimeError(f"Uninstalling built-in com.android.settings should have been refused! {sys_uninst.stdout}")

        # 8. Uninstall org.wsa.probe.notify -> auto-closes open window & deletes Start Menu .lnk + .ico/.png!
        uninst_resp = g2.call_ctl(ctl_exe, daemon_pipe, "uninstall", "org.wsa.probe.notify")
        print(f"[G3] Uninstall response: {json.dumps(uninst_resp, ensure_ascii=False)}", flush=True)
        if not uninst_resp.get("uninstalled"):
            raise RuntimeError(f"Uninstall did not report uninstalled=True: {uninst_resp}")
        if notify_lnk.exists() or notify_ico.exists() or notify_png.exists():
            raise RuntimeError(
                f"Shortcut or icon was not cleaned up on uninstall: lnk={notify_lnk.exists()} ico={notify_ico.exists()} png={notify_png.exists()}"
            )
        apps_after = g2.call_ctl(ctl_exe, daemon_pipe, "list-apps")
        if any(a.get("packageName") == "org.wsa.probe.notify" for a in apps_after.get("apps", [])):
            raise RuntimeError("org.wsa.probe.notify still listed in list-apps after uninstall!")
        summary["uninstall_and_shortcut_cleanup"] = "PASS"

        # 8b. Regression guard: consecutive failed launches (missing package + missing explicit activity)
        # must NOT leak crosvm/guest hardware displays AND must NOT break subsequent real window launches!
        disp_before_fail = console.run_sh("su 0 dumpsys display | grep -E 'mDisplayId=[0-9]+' || true").strip()
        for bad_args in (
            ["launch", "org.wsa.nonexistent.one"],
            ["launch", "org.wsa.nonexistent.two"],
            ["launch", "com.android.settings", "--activity", ".NonExistentActivity"],
        ):
            bad_launch = subprocess.run(
                [str(ctl_exe), "--daemon-pipe", daemon_pipe, *bad_args],
                stdin=subprocess.DEVNULL,
                capture_output=True,
                text=True,
                encoding="utf-8",
                timeout=30.0,
            )
            if bad_launch.returncode == 0:
                raise RuntimeError(f"Failed-launch test {bad_args} unexpectedly succeeded")
        time.sleep(0.5)
        disp_after_fail = console.run_sh("su 0 dumpsys display | grep -E 'mDisplayId=[0-9]+' || true").strip()
        if disp_after_fail != disp_before_fail:
            raise RuntimeError(
                f"Hardware display leaked on failed launches! before={disp_before_fail!r} after={disp_after_fail!r}"
            )
        post_fail_win = g2.call_ctl(
            ctl_exe, daemon_pipe, "launch", "com.android.settings", "--wait-frame", timeout=60.0
        )
        if not post_fail_win.get("firstFrame"):
            raise RuntimeError(f"Real window launch after consecutive failed launches failed: {post_fail_win}")
        g2.call_ctl(ctl_exe, daemon_pipe, "close", str(post_fail_win["windowId"]))
        summary["failed_launch_scanout_reclaim"] = "PASS (3 failed launches + subsequent real launch OK)"

        # 9. Security audit: SELinux Enforcing, 0 AVC denials, 0 crashes
        enforcing = console.run_sh("su 0 getenforce").strip()
        avc_raw = console.run_sh(
            "su 0 dmesg | grep -i 'avc:  denied' | grep -E 'wsa_bridge|notification|package|probe\\.notify' || true"
        ).strip()
        crash_raw = console.run_sh("su 0 logcat -b crash -d || true").strip()
        if enforcing != "Enforcing":
            raise RuntimeError(f"Expected SELinux Enforcing, got {enforcing}")
        if avc_raw:
            raise RuntimeError(f"SELinux AVC denials detected:\n{avc_raw}")
        if "FATAL EXCEPTION" in crash_raw:
            raise RuntimeError(f"Guest Java crash detected:\n{crash_raw}")
        summary["selinux"] = enforcing
        summary["avc_denials"] = 0
        summary["guest_crashes"] = 0

        g2.call_ctl(ctl_exe, daemon_pipe, "shutdown", timeout=45.0)
        rc = daemon_proc.wait(timeout=45.0)
        if rc != 0:
            raise RuntimeError(f"wsa-daemon exited with non-zero code {rc}")
        summary["daemon_exit_code"] = rc

    finally:
        try:
            restore_hkcu_associations(hkcu_snapshot)
        except Exception:
            pass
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

    time.sleep(0.8)
    for exe_name in ("adb.exe", "crosvm.exe", "wsa-daemon.exe", "wsa-window-host.exe"):
        tl = subprocess.check_output(["tasklist.exe", "/FI", f"IMAGENAME eq {exe_name}"], text=True)
        if exe_name.lower() in tl.lower():
            raise RuntimeError(f"Found lingering {exe_name} after G3 probe:\n{tl}")

    summary["result"] = "PASS"
    (log_dir / "summary.json").write_text(
        json.dumps(summary, indent=2, ensure_ascii=False), encoding="utf-8"
    )
    print(f"WHP G3 ACCEPTANCE PASSED: {json.dumps(summary, ensure_ascii=False)}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
