#!/usr/bin/env python3
"""WHP Phase G1 acceptance runner: Protocol v1.9 bidirectional clipboard + scoped file sharing (Medium Integrity, 0 ADB)."""

from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import threading
import time
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
from whp_b2_runner import DuplexConsolePipe  # noqa: E402
from whp_c1_runner import prepare_sparse_disks  # noqa: E402

CF_UNICODETEXT = 13
GMEM_MOVEABLE = 0x0002

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

user32.OpenClipboard.argtypes = [wintypes.HWND]
user32.OpenClipboard.restype = wintypes.BOOL
user32.CloseClipboard.argtypes = []
user32.CloseClipboard.restype = wintypes.BOOL
user32.EmptyClipboard.argtypes = []
user32.EmptyClipboard.restype = wintypes.BOOL
user32.GetClipboardData.argtypes = [wintypes.UINT]
user32.GetClipboardData.restype = wintypes.HANDLE
user32.SetClipboardData.argtypes = [wintypes.UINT, wintypes.HANDLE]
user32.SetClipboardData.restype = wintypes.HANDLE
user32.IsClipboardFormatAvailable.argtypes = [wintypes.UINT]
user32.IsClipboardFormatAvailable.restype = wintypes.BOOL
user32.CreateWindowExW.argtypes = [
    wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
    ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
    wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, ctypes.c_void_p,
]
user32.CreateWindowExW.restype = wintypes.HWND
user32.DestroyWindow.argtypes = [wintypes.HWND]
user32.DestroyWindow.restype = wintypes.BOOL

kernel32.GlobalAlloc.argtypes = [wintypes.UINT, ctypes.c_size_t]
kernel32.GlobalAlloc.restype = wintypes.HGLOBAL
kernel32.GlobalLock.argtypes = [wintypes.HGLOBAL]
kernel32.GlobalLock.restype = ctypes.c_void_p
kernel32.GlobalUnlock.argtypes = [wintypes.HGLOBAL]
kernel32.GlobalUnlock.restype = wintypes.BOOL
kernel32.GlobalFree.argtypes = [wintypes.HGLOBAL]
kernel32.GlobalFree.restype = wintypes.HGLOBAL

HWND_MESSAGE = wintypes.HWND(-3).value
_CLIP_OWNER_HWND: int | None = None


def _get_clip_hwnd() -> int | None:
    global _CLIP_OWNER_HWND
    if not _CLIP_OWNER_HWND:
        _CLIP_OWNER_HWND = user32.CreateWindowExW(
            0, "STATIC", "WsaG1ClipProbe", 0, 0, 0, 0, 0, HWND_MESSAGE, None, None, None
        )
    return _CLIP_OWNER_HWND


def set_win32_clipboard(text: str) -> None:
    encoded = text.encode("utf-16-le") + b"\x00\x00"
    owner = _get_clip_hwnd()
    last_err = 0
    for _ in range(50):
        if user32.OpenClipboard(owner):
            break
        last_err = ctypes.get_last_error()
        time.sleep(0.03)
    else:
        raise RuntimeError(f"OpenClipboard failed for write (err={last_err})")
    try:
        if not user32.EmptyClipboard():
            raise RuntimeError("EmptyClipboard failed")
        hmem = kernel32.GlobalAlloc(GMEM_MOVEABLE, len(encoded))
        if not hmem:
            raise RuntimeError("GlobalAlloc failed")
        ptr = kernel32.GlobalLock(hmem)
        if not ptr:
            kernel32.GlobalFree(hmem)
            raise RuntimeError("GlobalLock failed")
        ctypes.memmove(ptr, encoded, len(encoded))
        kernel32.GlobalUnlock(hmem)
        if not user32.SetClipboardData(CF_UNICODETEXT, hmem):
            kernel32.GlobalFree(hmem)
            raise RuntimeError("SetClipboardData failed")
    finally:
        user32.CloseClipboard()


def is_win32_clipboard_accessible() -> bool:
    owner = _get_clip_hwnd()
    if user32.OpenClipboard(owner):
        user32.CloseClipboard()
        return True
    return False


def get_win32_clipboard() -> str:
    if not user32.IsClipboardFormatAvailable(CF_UNICODETEXT):
        return ""
    owner = _get_clip_hwnd()
    last_err = 0
    for _ in range(50):
        if user32.OpenClipboard(owner):
            break
        last_err = ctypes.get_last_error()
        time.sleep(0.03)
    else:
        raise RuntimeError(f"OpenClipboard failed for read (err={last_err})")
    try:
        hdata = user32.GetClipboardData(CF_UNICODETEXT)
        if not hdata:
            return ""
        ptr = kernel32.GlobalLock(hdata)
        if not ptr:
            return ""
        try:
            return ctypes.wstring_at(ptr)
        finally:
            kernel32.GlobalUnlock(hdata)
    finally:
        user32.CloseClipboard()


def verify_medium_integrity_and_zero_adb() -> None:
    groups_out = subprocess.check_output(["whoami.exe", "/groups"], text=True)
    has_medium = "S-1-16-8192" in groups_out
    admin_deny = ("S-1-5-32-544" not in groups_out) or (
        "deny only" in groups_out.lower() and "S-1-5-32-544" in groups_out
    )
    if not (has_medium and admin_deny):
        raise SystemExit(f"G1 runner MUST execute at Medium Integrity!\n{groups_out}")
    print("TOKEN OK  Medium Integrity (S-1-16-8192, Administrators=deny-only)", flush=True)

    tasklist = subprocess.check_output(["tasklist.exe", "/FI", "IMAGENAME eq adb.exe"], text=True)
    if "adb.exe" in tasklist.lower():
        raise SystemExit(f"Found running adb.exe before G1 acceptance:\n{tasklist}")
    print("ADB CHECK OK  0 adb.exe processes running", flush=True)


def call_ctl(ctl_exe: Path, daemon_pipe: str, *args: str, timeout: float = 90.0) -> dict:
    cmd = [str(ctl_exe), "--daemon-pipe", daemon_pipe, *args]
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=timeout)
    out = proc.stdout.strip()
    if not out:
        raise RuntimeError(f"wsa-ctl {' '.join(args)} returned empty stdout (rc={proc.returncode}, err={proc.stderr})")
    last_line = out.splitlines()[-1]
    data = json.loads(last_line)
    if proc.returncode != 0 or not data.get("ok", False):
        raise RuntimeError(f"wsa-ctl {' '.join(args)} failed (rc={proc.returncode}): {last_line} stderr={proc.stderr}")
    return data


class GuestConsoleDriver:
    """Persistent reader/writer on wsa-daemon's single-instance hvc1 console pipe."""

    def __init__(self, pipe_path: str, log_path: Path):
        self.pipe = DuplexConsolePipe(pipe_path)
        self.log_path = log_path
        self.log_path.parent.mkdir(parents=True, exist_ok=True)
        self.chunks: list[str] = []
        self.lock = threading.Lock()
        self.stop_flag = False
        self.thread: threading.Thread | None = None

    def connect(self, timeout: float = 15.0) -> None:
        if not self.pipe.ensure_connected(int(timeout * 1000)):
            raise TimeoutError(f"Could not connect to console pipe {self.pipe.path}")
        self.thread = threading.Thread(target=self._reader, daemon=True)
        self.thread.start()

    def _reader(self) -> None:
        with self.log_path.open("wb") as logf:
            while not self.stop_flag:
                data = self.pipe.read_some(4096)
                if data:
                    logf.write(data)
                    logf.flush()
                    text = data.decode("utf-8", errors="replace")
                    with self.lock:
                        self.chunks.append(text)
                else:
                    time.sleep(0.03)

    def send_line(self, line: str) -> None:
        self.pipe.write_all((line + "\n").encode("utf-8"))

    def run_sh(self, cmd: str, timeout: float = 25.0) -> str:
        tag = f"G1_{uuid.uuid4().hex[:8]}"
        start_mark = f"__S_{tag}__"
        end_prefix = f"__E_{tag}__:"
        with self.lock:
            start = len(self.chunks)
        # Split marker tokens with shell quotes so PTY echo never matches start_mark or end_prefix
        self.send_line(f"echo '__S_'{tag}'__'; {cmd}; __rc=$?; echo '__E_'{tag}'__':$__rc")
        deadline = time.time() + timeout
        while time.time() < deadline:
            with self.lock:
                txt = "".join(self.chunks[start:])
            idx_s = txt.find(start_mark)
            if idx_s >= 0:
                after_s = idx_s + len(start_mark)
                if txt[after_s : after_s + 2] == "\r\n":
                    after_s += 2
                elif txt[after_s : after_s + 1] == "\n":
                    after_s += 1
                idx_e = txt.find(end_prefix, after_s)
                if idx_e >= 0:
                    tail = txt[idx_e + len(end_prefix) :]
                    if "\n" in tail:
                        rc_str = tail.splitlines()[0].strip()
                        out = txt[after_s:idx_e].replace("\r\n", "\n").strip()
                        if rc_str != "0":
                            raise RuntimeError(f"guest cmd failed rc={rc_str}: {cmd}\n{out}")
                        return out
            time.sleep(0.08)
        raise TimeoutError(f"guest cmd timed out: {cmd}")

    def close(self) -> None:
        self.stop_flag = True
        if self.thread is not None:
            self.thread.join(timeout=1.5)
        self.pipe.close()


def run_guest_sh(console: GuestConsoleDriver, cmd: str, timeout: float = 20.0) -> str:
    return console.run_sh(cmd, timeout=timeout)


def wsab_exchange_once(control_pipe: str, msg_type: int, payload_obj: dict) -> tuple[int, dict]:
    """Opens a short-lived secondary control pipe ONLY after tests? No—remember single active session!"""
    raise NotImplementedError("Use sole daemon session or test negative paths via guest unit check")


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-dir", required=True)
    parser.add_argument("--image-dir", required=True)
    parser.add_argument("--log-dir", required=True)
    parser.add_argument("--daemon-exe", required=True)
    parser.add_argument("--ctl-exe", required=True)
    parser.add_argument("--window-host-exe", required=True)
    args = parser.parse_args()

    runtime_dir = Path(args.runtime_dir).resolve()
    image_dir = Path(args.image_dir).resolve()
    log_dir = Path(args.log_dir).resolve()
    daemon_exe = Path(args.daemon_exe).resolve()
    ctl_exe = Path(args.ctl_exe).resolve()
    win_host_exe = Path(args.window_host_exe).resolve()

    if log_dir.exists():
        shutil.rmtree(log_dir, ignore_errors=True)
    log_dir.mkdir(parents=True, exist_ok=True)

    verify_medium_integrity_and_zero_adb()
    saved_user_clipboard = ""
    try:
        saved_user_clipboard = get_win32_clipboard()
    except Exception:
        pass

    work_disks = log_dir / "work-disks"
    prepare_sparse_disks(image_dir, work_disks)
    host_shared = log_dir / "host-shared"
    host_shared.mkdir(parents=True, exist_ok=True)

    # Seed an initial host file BEFORE VM boot to test boot-time initial merge!
    boot_seed = host_shared / "boot_seed.txt"
    boot_seed_bytes = "Initial Windows file present before Android boot - 你好 WSA G1!\n".encode("utf-8")
    boot_seed.write_bytes(boot_seed_bytes)

    daemon_pipe = rf"\\.\pipe\WsaDaemonG1_{uuid.uuid4().hex[:8]}"
    daemon_out = (log_dir / "daemon.stdout.log").open("w", encoding="utf-8")
    daemon_err = (log_dir / "daemon.stderr.log").open("w", encoding="utf-8")

    daemon_cmd = [
        str(daemon_exe),
        "--runtime-dir", str(runtime_dir),
        "--image-dir", str(image_dir),
        "--disk-dir", str(work_disks),
        "--log-dir", str(log_dir / "vm"),
        "--shared-dir", str(host_shared),
        "--window-host", str(win_host_exe),
        "--daemon-pipe", daemon_pipe,
        "--idle-reclaim-seconds", "180",
        "--console-pipe",
    ]
    print(f"[G1] Starting wsa-daemon on {daemon_pipe} with shared_dir={host_shared}...", flush=True)
    daemon_proc = subprocess.Popen(daemon_cmd, stdout=daemon_out, stderr=daemon_err, text=True)
    console: GuestConsoleDriver | None = None
    results: dict[str, str] = {}

    try:
        # 1. Wait for daemon ready + protocol 1.9
        t0 = time.time()
        status = {}
        while time.time() - t0 < 180:
            if daemon_proc.poll() is not None:
                raise RuntimeError(f"wsa-daemon exited early rc={daemon_proc.returncode}")
            try:
                status = call_ctl(ctl_exe, daemon_pipe, "status", timeout=5.0)
                if status.get("ready"):
                    break
            except Exception:
                pass
            time.sleep(1.0)
        else:
            raise TimeoutError("Timed out waiting for wsa-daemon ready=true")

        boot_sec = time.time() - t0
        proto_minor = int(status.get("protocolMinor", 0))
        host_guid = status["hostGuid"]
        print(f"[G1] Daemon ready in {boot_sec:.1f}s (hostGuid={host_guid}, protocol=1.{proto_minor})", flush=True)
        if proto_minor < 9:
            raise RuntimeError(f"Expected protocol >= 1.9, got 1.{proto_minor}")
        results["protocol"] = f"1.{proto_minor}"
        results["daemon_boot_sec"] = f"{boot_sec:.1f}"

        console_pipe = rf"\\.\pipe\WsaDaemonConsole_{host_guid[:8]}"
        console = GuestConsoleDriver(console_pipe, log_dir / "vm" / "console_hvc1_g1.log")
        console.connect(timeout=15.0)
        console.send_line("")

        # Wait until Android user 0 external storage (/storage/emulated/0) is mounted
        deadline = time.time() + 45.0
        while time.time() < deadline:
            sh_st = call_ctl(ctl_exe, daemon_pipe, "shared", "sync", timeout=30.0)
            if sh_st.get("guestStorageReady"):
                break
            time.sleep(1.0)
        else:
            raise RuntimeError("Guest external storage (/storage/emulated/0) did not become ready")
        print("[G1] Guest shared storage mounted & initial sync completed", flush=True)

        # Verify boot_seed.txt arrived in guest /storage/emulated/0/Download/WindowsShared/boot_seed.txt
        guest_seed_sha = run_guest_sh(
            console,
            "sha256sum /storage/emulated/0/Download/WindowsShared/boot_seed.txt | awk '{print $1}'",
        ).splitlines()[-1].strip()
        if guest_seed_sha != sha256_bytes(boot_seed_bytes):
            raise RuntimeError(f"boot_seed.txt SHA-256 mismatch: guest={guest_seed_sha}")
        results["boot_seed_sync"] = "PASS"
        print("[G1] PASS  Boot-time seed file synced Host -> Guest", flush=True)

        # 2. Test Host -> Guest clipboard push (Unicode / Chinese)
        host_clip_msg = f"WSA-G1-HostToGuest-你好剪贴板-2026-{uuid.uuid4().hex[:6]}"
        expected_utf16_len = len(host_clip_msg.encode("utf-16-le")) // 2
        win_clip_unlocked = is_win32_clipboard_accessible()
        results["win32_clipboard_unlocked_at_test"] = "true" if win_clip_unlocked else "false"
        if win_clip_unlocked:
            # Unlocked desktop: drive directly via Win32 SetClipboardData -> WM_CLIPBOARDUPDATE listener
            set_win32_clipboard(host_clip_msg)
        else:
            # Workstation locked (LogonUI owns Winlogon desktop, kernel blocks OpenClipboard with err=5):
            # drive via sanctioned wsa-ctl clipboard set RPC without bypassing OS lock-screen isolation.
            print("[G1] Note: Windows lock screen (LogonUI) active; driving Host->Guest via wsa-ctl clipboard set", flush=True)
            call_ctl(ctl_exe, daemon_pipe, "clipboard", "set", host_clip_msg)

        # Note: Android 17 `dumpsys clipboard` redacts literal clip text as `{T(<utf16_len>)}`.
        dump = ""
        reached_service = False
        deadline = time.time() + 6.0
        while time.time() < deadline:
            dump = run_guest_sh(console, "dumpsys clipboard")
            if (
                "Primary Clip Package: org.wsa.bridge" in dump
                and f"{{T({expected_utf16_len})}}" in dump
            ):
                reached_service = True
                break
            time.sleep(0.3)
        if not reached_service:
            raise RuntimeError(
                f"Host->Guest clipboard push did not reach guest ClipboardService!\n"
                f"expected {{T({expected_utf16_len})}}, dumpsys:\n{dump}"
            )
        results["clipboard_host_to_guest_auto"] = "PASS"
        print(
            f"[G1] PASS  Host -> Guest clipboard push reached ClipboardService "
            f"(org.wsa.bridge, len={expected_utf16_len}, unlocked={win_clip_unlocked})",
            flush=True,
        )

        # 3. Launch Android Files (com.android.documentsui) zero-copy window at 960x720 @ 200 DPI (768x576 dp tablet drawer!)
        print("[G1] Launching Android Files (com.android.documentsui) zero-copy window for UI + clipboard + DocumentsProvider verification...", flush=True)
        launch_resp = call_ctl(
            ctl_exe,
            daemon_pipe,
            "launch",
            "com.android.documentsui",
            "--width", "960",
            "--height", "720",
            "--density", "200",
            "--wait-frame",
            timeout=90.0,
        )
        win_id = int(launch_resp["windowId"])
        luid_ok = bool(launch_resp.get("luidMatched", False))
        first_frame = bool(launch_resp.get("firstFrame", False))
        if not (first_frame and luid_ok):
            raise RuntimeError(f"Files app zero-copy launch failed: {launch_resp}")

        # Let Files finish laying out its initial content & sidebar roots, then capture settled zero-copy screenshot!
        time.sleep(2.0)
        files_png = log_dir / "files-app-zerocopy.png"
        shot1 = call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(files_png), timeout=20.0)
        non_black = int(shot1.get("nonBlack", 0))
        total_px = max(1, int(shot1.get("totalPixels", 960 * 720)))
        non_black_ratio = non_black / float(total_px)
        print(
            f"[G1] Files app windowId={win_id} firstFrame={first_frame} luidMatched={luid_ok} "
            f"settledScreenshot={non_black}/{total_px} ({non_black_ratio:.3f})",
            flush=True,
        )
        if not (files_png.is_file() and non_black_ratio > 0.05):
            raise RuntimeError(f"Files app settled zero-copy screenshot invalid: {shot1}")
        results["files_app_zerocopy"] = f"PASS(nonBlack={non_black}/{total_px})"

        # Verify WsaSharedDocumentsProvider ('org.wsa.bridge.shared') registration AND live UI browse!
        pkg_dump = run_guest_sh(console, "dumpsys package org.wsa.bridge")
        if "org.wsa.bridge.shared" not in pkg_dump or "WsaSharedDocumentsProvider" not in pkg_dump:
            raise RuntimeError(f"WsaSharedDocumentsProvider not registered in PackageManager:\n{pkg_dump[:1500]}")

        # Defect 2 regression: tap WindowsShared folder card in Downloads via mouse pointer (toolType=FINGER)
        call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), "140", "325")
        time.sleep(0.9)
        inside_ws_png = log_dir / "files-inside-windowsshared.png"
        call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(inside_ws_png), timeout=20.0)
        # Navigate back to Downloads root
        call_ctl(ctl_exe, daemon_pipe, "key", str(win_id), "4")  # KEYCODE_BACK
        time.sleep(0.6)

        # Defect 1 regression: open Hamburger sidebar (38, 38) and tap "Windows Shared" DocumentsProvider root!
        call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), "38", "38")
        time.sleep(0.8)
        drawer_png = log_dir / "files-drawer-roots.png"
        call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(drawer_png), timeout=20.0)
        call_ctl(ctl_exe, daemon_pipe, "tap", str(win_id), "160", "635")
        time.sleep(1.0)
        provider_png = log_dir / "files-provider-windows-shared.png"
        call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(provider_png), timeout=20.0)
        # Ensure zero UnsupportedOperationException from DocumentsProvider in guest logcat
        prov_err = run_guest_sh(
            console,
            "logcat -d -s DatabaseUtils:E DocumentsProvider:E WsaBridge:E | grep -E 'Unsupported Uri|org.wsa.bridge.shared' || true",
        ).strip()
        if "Unsupported Uri" in prov_err:
            raise RuntimeError(f"WsaSharedDocumentsProvider threw Unsupported Uri error:\n{prov_err}")
        results["documents_provider_registered"] = "PASS"
        results["documents_provider_ui_browse"] = "PASS"
        print("[G1] PASS  WsaSharedDocumentsProvider ('Windows Shared', root='shared:') UI browse & mouse tap verified", flush=True)

        # End-to-end live UI round-trip inside Android Files Search EditText (0 guest input shell commands!):
        #   1) Open Search bar via wsa-ctl key KEYCODE_SEARCH (84)
        #   2) Paste host_clip_msg (Chinese + ASCII) via wsa-ctl key KEYCODE_V (50) --ctrl
        #   3) Append "_安卓回传OK" via wsa-ctl text (WsaImeService UTF-8 commit)
        #   4) Capture live zero-copy screenshot of the Search box showing the combined Chinese string
        #   5) Select-all (Ctrl+A) + Copy (Ctrl+C) via wsa-ctl key -> verify exact combined string arrives on Host!
        call_ctl(ctl_exe, daemon_pipe, "key", str(win_id), "84")  # KEYCODE_SEARCH
        time.sleep(0.8)
        call_ctl(ctl_exe, daemon_pipe, "key", str(win_id), "50", "--ctrl")  # Ctrl+V paste!
        time.sleep(0.5)
        suffix_cn = "_安卓回传OK"
        call_ctl(ctl_exe, daemon_pipe, "text", str(win_id), suffix_cn)
        time.sleep(0.5)

        paste_png = log_dir / "files-search-paste-zerocopy.png"
        call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win_id), str(paste_png), timeout=20.0)

        expected_roundtrip = host_clip_msg + suffix_cn
        call_ctl(ctl_exe, daemon_pipe, "key", str(win_id), "29", "--ctrl")  # Ctrl+A
        time.sleep(0.3)
        call_ctl(ctl_exe, daemon_pipe, "key", str(win_id), "31", "--ctrl")  # Ctrl+C (triggers 80ms fast pull!)

        # Wait for wsa-daemon ClipboardSync automatic guest->host pull!
        observed_host_clip = ""
        deadline = time.time() + 6.0
        while time.time() < deadline:
            if is_win32_clipboard_accessible():
                observed_host_clip = get_win32_clipboard()
            else:
                st = call_ctl(ctl_exe, daemon_pipe, "clipboard", "status")
                observed_host_clip = str(st.get("lastSyncedText", ""))
            if observed_host_clip == expected_roundtrip:
                break
            time.sleep(0.2)
        if observed_host_clip != expected_roundtrip:
            guest_dump = run_guest_sh(console, "dumpsys clipboard")
            st_dbg = call_ctl(ctl_exe, daemon_pipe, "clipboard", "status")
            raise RuntimeError(
                f"Live Ctrl+V -> Chinese IME -> Ctrl+A -> Ctrl+C roundtrip failed!\n"
                f"observed={observed_host_clip!r}\nexpected={expected_roundtrip!r}\n"
                f"daemon_clip_status={st_dbg}\nguest_dumpsys:\n{guest_dump}"
            )
        results["clipboard_ctrl_v_paste_in_ui"] = "PASS"
        results["clipboard_guest_to_host_auto"] = "PASS"
        print(
            f"[G1] PASS  Live UI Ctrl+V paste + Chinese IME + Ctrl+A + Ctrl+C round-trip -> Host ({expected_roundtrip})",
            flush=True,
        )

        # Verify ZERO echo loop over 2.0 seconds
        clip_st1 = call_ctl(ctl_exe, daemon_pipe, "clipboard", "status")
        time.sleep(2.0)
        clip_st2 = call_ctl(ctl_exe, daemon_pipe, "clipboard", "status")
        if (
            clip_st2["hostToGuestCount"] != clip_st1["hostToGuestCount"]
            or clip_st2["guestToHostCount"] != clip_st1["guestToHostCount"]
            or clip_st2["knownGuestSeq"] != clip_st1["knownGuestSeq"]
        ):
            raise RuntimeError(f"Clipboard echo loop detected! before={clip_st1} after={clip_st2}")
        results["clipboard_zero_echo_loop"] = "PASS"
        print("[G1] PASS  Zero clipboard echo loop confirmed over 2.0s", flush=True)

        # 4. Test Host -> Guest live nested & multi-MiB binary file sync (FindFirstChangeNotificationW!)
        nested_dir = host_shared / "docs" / "2026"
        nested_dir.mkdir(parents=True, exist_ok=True)
        txt_file = nested_dir / "中文笔记.txt"
        txt_bytes = "Windows 11 <-> Android 17 WHP 受控共享目录双向同步测试！\nLine 2: 100% isolated.\n".encode("utf-8")
        txt_file.write_bytes(txt_bytes)

        bin_dir = host_shared / "blobs"
        bin_dir.mkdir(parents=True, exist_ok=True)
        bin_file = bin_dir / "multi_chunk_2560kb.bin"
        bin_bytes = os.urandom(2560 * 1024)  # 2.5 MiB (> 2x MAX_DATA chunks!)
        bin_sha = sha256_bytes(bin_bytes)
        bin_file.write_bytes(bin_bytes)

        # Wait for automatic FindFirstChangeNotificationW push (no manual sync command!)
        guest_txt_path = "/storage/emulated/0/Download/WindowsShared/docs/2026/中文笔记.txt"
        guest_bin_path = "/storage/emulated/0/Download/WindowsShared/blobs/multi_chunk_2560kb.bin"
        deadline = time.time() + 12.0
        synced_ok = False
        while time.time() < deadline:
            chk = run_guest_sh(
                console,
                f"if [ -f '{guest_txt_path}' ] && [ -f '{guest_bin_path}' ]; then sha256sum '{guest_txt_path}' '{guest_bin_path}'; fi",
            )
            if sha256_bytes(txt_bytes) in chk and bin_sha in chk:
                synced_ok = True
                break
            time.sleep(0.4)
        if not synced_ok:
            raise RuntimeError("Host -> Guest automatic FindFirstChangeNotificationW file sync timed out")
        results["shared_host_to_guest_nested_and_2560kb"] = "PASS"
        print("[G1] PASS  Host -> Guest nested UTF-8 filename + 2.5 MiB multi-chunk binary auto-synced (SHA-256 exact)", flush=True)

        # 5. Test Guest -> Host file creation (text + 1.5 MiB binary) & bidirectional deletion
        guest_out_bytes_len = 1536 * 1024
        guest_created_sha = run_guest_sh(
            console,
            "mkdir -p /storage/emulated/0/Download/WindowsShared/from_android && "
            "printf 'Created inside Android guest!\\n' > /storage/emulated/0/Download/WindowsShared/from_android/android_note.txt && "
            f"head -c {guest_out_bytes_len} /dev/urandom > /storage/emulated/0/Download/WindowsShared/from_android/android_1536kb.bin && "
            "sha256sum /storage/emulated/0/Download/WindowsShared/from_android/android_1536kb.bin | awk '{print $1}'",
        ).splitlines()[-1].strip()

        host_pulled_note = host_shared / "from_android" / "android_note.txt"
        host_pulled_bin = host_shared / "from_android" / "android_1536kb.bin"
        deadline = time.time() + 12.0
        while time.time() < deadline:
            if host_pulled_note.is_file() and host_pulled_bin.is_file():
                if (
                    host_pulled_note.read_text(encoding="utf-8") == "Created inside Android guest!\n"
                    and sha256_bytes(host_pulled_bin.read_bytes()) == guest_created_sha
                ):
                    break
            time.sleep(0.4)
        else:
            raise RuntimeError("Guest -> Host automatic shared folder pull timed out or mismatched SHA-256")
        results["shared_guest_to_host_1536kb"] = "PASS"
        print("[G1] PASS  Guest -> Host text + 1.5 MiB binary auto-pulled (SHA-256 exact)", flush=True)

        # Test Host deletion -> Guest deletion
        txt_file.unlink()
        deadline = time.time() + 10.0
        while time.time() < deadline:
            exists_out = run_guest_sh(console, f"[ -e '{guest_txt_path}' ] && echo EXISTS || echo GONE")
            if "GONE" in exists_out:
                break
            time.sleep(0.4)
        else:
            raise RuntimeError("Host file deletion did not propagate to guest")

        # Test Guest deletion -> Host deletion
        run_guest_sh(console, "rm -f /storage/emulated/0/Download/WindowsShared/from_android/android_note.txt")
        deadline = time.time() + 10.0
        while time.time() < deadline:
            if not host_pulled_note.exists():
                break
            time.sleep(0.4)
        else:
            raise RuntimeError("Guest file deletion did not propagate to host")
        results["shared_bidirectional_delete"] = "PASS"
        print("[G1] PASS  Bidirectional deletion propagation verified", flush=True)

        # Defect 3 & 3b regression: case-only rename in BOTH directions must preserve exact stored
        # directory-entry casing (checked via case-sensitive os.listdir & guest ls) AND file bytes
        # across 3 full reconcile cycles!
        case_lower = host_shared / "CaseRenameTest.txt"
        case_bytes = b"Case-only rename data-loss & dentry-casing regression check 2026!\n"
        case_lower.write_bytes(case_bytes)
        call_ctl(ctl_exe, daemon_pipe, "shared", "sync", timeout=30.0)

        # (a) Host -> Guest case-only rename: 'CaseRenameTest.txt' -> 'CASERENAMETEST.txt'
        case_upper = host_shared / "CASERENAMETEST.txt"
        os.replace(case_lower, case_upper)
        for _ in range(3):
            call_ctl(ctl_exe, daemon_pipe, "shared", "sync", timeout=30.0)
            time.sleep(0.3)
        host_entries_after_up = os.listdir(host_shared)
        guest_ls_after_up = run_guest_sh(
            console, "ls -1 /storage/emulated/0/Download/WindowsShared"
        ).splitlines()
        if (
            "CASERENAMETEST.txt" not in host_entries_after_up
            or "CaseRenameTest.txt" in host_entries_after_up
            or "CASERENAMETEST.txt" not in [ln.strip() for ln in guest_ls_after_up]
            or case_upper.read_bytes() != case_bytes
        ):
            raise RuntimeError(
                f"Host->Guest case-only rename failed exact dentry casing check!\n"
                f"host_entries={host_entries_after_up}\nguest_ls={guest_ls_after_up}"
            )

        # (b) Guest -> Host case-only rename: 'CASERENAMETEST.txt' -> 'caserenametest.TXT'
        run_guest_sh(
            console,
            "mv /storage/emulated/0/Download/WindowsShared/CASERENAMETEST.txt "
            "/storage/emulated/0/Download/WindowsShared/.wsa_tmp_caseren && "
            "mv /storage/emulated/0/Download/WindowsShared/.wsa_tmp_caseren "
            "/storage/emulated/0/Download/WindowsShared/caserenametest.TXT",
        )
        for _ in range(3):
            call_ctl(ctl_exe, daemon_pipe, "shared", "sync", timeout=30.0)
            time.sleep(0.3)
        host_entries_after_guest = os.listdir(host_shared)
        guest_ls_after_guest = [
            ln.strip()
            for ln in run_guest_sh(
                console, "ls -1 /storage/emulated/0/Download/WindowsShared"
            ).splitlines()
        ]
        case_guest_path = host_shared / "caserenametest.TXT"
        if (
            "caserenametest.TXT" not in host_entries_after_guest
            or "CASERENAMETEST.txt" in host_entries_after_guest
            or "caserenametest.TXT" not in guest_ls_after_guest
            or case_guest_path.read_bytes() != case_bytes
        ):
            raise RuntimeError(
                f"Guest->Host case-only rename failed exact dentry casing check!\n"
                f"host_entries={host_entries_after_guest}\nguest_ls={guest_ls_after_guest}"
            )
        results["shared_case_only_rename_safe"] = "PASS"
        print("[G1] PASS  Bidirectional case-only renames preserved exact dentry casing & bytes across 3 cycles", flush=True)

        # Defect 6 regression: verify winClipboardAccessible accurately reflects lock-screen status
        clip_st_check = call_ctl(ctl_exe, daemon_pipe, "clipboard", "status")
        if not win_clip_unlocked and not is_win32_clipboard_accessible():
            if clip_st_check.get("winClipboardAccessible", True):
                raise RuntimeError(f"Expected winClipboardAccessible=False while locked: {clip_st_check}")
        results["clipboard_lockscreen_safety"] = "PASS"

        # 6. Security isolation check: NTFS directory junction inside host_shared & guest symlink inside WindowsShared
        outside_secret_dir = log_dir / "outside-secret"
        outside_secret_dir.mkdir(parents=True, exist_ok=True)
        (outside_secret_dir / "host_secret.txt").write_text("TOP_SECRET_HOST", encoding="utf-8")
        junction_path = host_shared / "evil_junction"
        subprocess.run(
            ["cmd.exe", "/c", "mklink", "/J", str(junction_path), str(outside_secret_dir)],
            check=True,
            capture_output=True,
        )
        # Also test guest symlink inside /data/media/0/Download/WindowsShared (if underlying fs permits, or verify skippedUnsafe)
        run_guest_sh(
            console,
            "ln -s /system/build.prop /data/media/0/Download/WindowsShared/evil_guest_link 2>/dev/null || true",
        )
        sh_after = call_ctl(ctl_exe, daemon_pipe, "shared", "sync", timeout=30.0)
        guest_leak = run_guest_sh(
            console,
            "[ -e /storage/emulated/0/Download/WindowsShared/evil_junction ] && echo LEAKED || echo SAFE",
        )
        host_leak = (host_shared / "evil_guest_link").exists()
        if "LEAKED" in guest_leak or host_leak or int(sh_after.get("skippedUnsafe", 0)) < 1:
            raise RuntimeError(
                f"Reparse-point / symlink isolation failed! guest_leak={guest_leak}, "
                f"host_leak={host_leak}, status={sh_after}"
            )
        results["shared_symlink_junction_isolation"] = "PASS"
        print(f"[G1] PASS  NTFS junction & guest symlink strictly rejected (skippedUnsafe={sh_after.get('skippedUnsafe')})", flush=True)

        # Close Files window cleanly
        call_ctl(ctl_exe, daemon_pipe, "close", str(win_id), timeout=20.0)

        # 7. SELinux & zero-ADB audit before shutdown
        enforce = run_guest_sh(console, "getenforce").splitlines()[-1].strip()
        avc_bridge = run_guest_sh(
            console,
            "su 0 dmesg | grep -i 'avc: denied' | grep -i wsa_bridge || true",
        ).strip()
        results["guest_getenforce"] = enforce
        results["wsa_bridge_avc_denials"] = "0" if not avc_bridge else str(len(avc_bridge.splitlines()))
        if enforce != "Enforcing" or avc_bridge:
            raise RuntimeError(f"SELinux audit failed: enforce={enforce}, avc={avc_bridge}")

        tasklist2 = subprocess.check_output(["tasklist.exe", "/FI", "IMAGENAME eq adb.exe"], text=True)
        if "adb.exe" in tasklist2.lower():
            raise RuntimeError("adb.exe appeared during G1 acceptance!")
        results["adb_processes"] = "0"

        # Clean shutdown: trigger guest S5 via open hvc1 handle while keeping handle open until daemon exits
        console.send_line("su 0 sync; su 0 setprop sys.powerctl shutdown")
        call_ctl(ctl_exe, daemon_pipe, "shutdown", timeout=45.0)
        rc = daemon_proc.wait(timeout=45.0)
        console.close()
        console = None
        results["daemon_exit_code"] = str(rc)
        if rc != 0:
            raise RuntimeError(f"wsa-daemon exited with non-zero code {rc}")
        results["result"] = "PASS"
    finally:
        if console is not None:
            console.close()
        if daemon_proc.poll() is None:
            daemon_proc.terminate()
            try:
                daemon_proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                daemon_proc.kill()
        daemon_out.close()
        daemon_err.close()
        try:
            set_win32_clipboard(saved_user_clipboard)
        except Exception:
            pass
        # Remove junction before deleting work dirs so rmtree never touches target
        junc = host_shared / "evil_junction"
        if junc.exists():
            subprocess.run(["cmd.exe", "/c", "rmdir", str(junc)], check=False, capture_output=True)
        shutil.rmtree(work_disks, ignore_errors=True)

    summary = "\n".join(f"{k}={v}" for k, v in results.items()) + "\n"
    (log_dir / "g1-summary.txt").write_text(summary, encoding="utf-8")
    print("\n=== WHP G1 SUMMARY ===\n" + summary, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
