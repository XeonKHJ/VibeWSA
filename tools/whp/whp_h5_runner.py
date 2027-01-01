#!/usr/bin/env python3
"""Windows Medium-Integrity WHP H5 acceptance runner:
1. D3D11VA/DXVA Hardware Video Decode -> Android MediaCodec/Codec2 (c2.wsa.{avc,hevc,vp9,av1}.decoder):
   1080p60 H.264, 4K30 H.264, and 1080p60 HEVC SW vs HW fps/CPU/drop-rate/parity benchmark
   + live zero-copy SurfaceView presentation screenshot (0 MF/H.264 imports on display PEs).
2. Windows Media Foundation -> Guest Virtual Camera2 AIDL HAL:
   deterministic synthetic test-pattern fallback AND real physical webcam capture (when present),
   verifying TextureView preview, YUV_420_888 live frames, valid 640x480 JPEG capture, and
   on-demand physical camera release on close.
3. Windows XInput/DirectInput Gamepad -> Host Bridge Protocol v1.12 WsaBridge:
   real hardware controller probe + dual-window simultaneous isolation (0 cross-window leakage)
   across both JSON button/motion and 44-byte binary FastInput kind=4 paths.
4. Sideloaded slim MSIX v1.12.0.0 lifecycle + zero-residual uninstall (0 ADB, pure Windows).
"""

from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import threading
import time
import uuid
import winreg

sys.path.insert(0, str(Path(__file__).resolve().parent))
import whp_g2_runner as g2  # noqa: E402
import whp_h3_runner as h3  # noqa: E402


def get_host_lan_ip() -> str:
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 53))
        return s.getsockname()[0]
    finally:
        s.close()


_k32 = ctypes.windll.kernel32
_PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
_TH32CS_SNAPPROCESS = 0x00000002


class _PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", wintypes.DWORD),
        ("cntUsage", wintypes.DWORD),
        ("th32ProcessID", wintypes.DWORD),
        ("th32DefaultHeapID", ctypes.c_size_t),
        ("th32ModuleID", wintypes.DWORD),
        ("cntThreads", wintypes.DWORD),
        ("th32ParentProcessID", wintypes.DWORD),
        ("pcPriClassBase", wintypes.LONG),
        ("dwFlags", wintypes.DWORD),
        ("szExeFile", wintypes.WCHAR * 260),
    ]


class _FILETIME(ctypes.Structure):
    _fields_ = [("dwLowDateTime", wintypes.DWORD), ("dwHighDateTime", wintypes.DWORD)]


def sample_crosvm_cpu_ms() -> float:
    """Return total kernel+user CPU time (ms) across all live crosvm.exe processes (guest vCPUs)."""
    snap = _k32.CreateToolhelp32Snapshot(_TH32CS_SNAPPROCESS, 0)
    if snap == wintypes.HANDLE(-1).value:
        return 0.0
    total_100ns = 0
    try:
        pe = _PROCESSENTRY32W()
        pe.dwSize = ctypes.sizeof(pe)
        ok = _k32.Process32FirstW(snap, ctypes.byref(pe))
        while ok:
            if pe.szExeFile.lower() == "crosvm.exe":
                h = _k32.OpenProcess(_PROCESS_QUERY_LIMITED_INFORMATION, False, pe.th32ProcessID)
                if h:
                    try:
                        ct, et, kt, ut = _FILETIME(), _FILETIME(), _FILETIME(), _FILETIME()
                        if _k32.GetProcessTimes(h, ctypes.byref(ct), ctypes.byref(et), ctypes.byref(kt), ctypes.byref(ut)):
                            k = (kt.dwHighDateTime << 32) | kt.dwLowDateTime
                            u = (ut.dwHighDateTime << 32) | ut.dwLowDateTime
                            total_100ns += k + u
                    finally:
                        _k32.CloseHandle(h)
            ok = _k32.Process32NextW(snap, ctypes.byref(pe))
    finally:
        _k32.CloseHandle(snap)
    return total_100ns / 10_000.0


def query_windows_webcam_consent(pfn_prefix: str = "Org.Wsa.Whp.Subsystem_") -> tuple[str, str]:
    """Read-only check of Windows 11 Camera Privacy ConsentStore (never modifies OS consent state).

    Returns (packaged_consent, nonpackaged_consent) where each is e.g. 'Allow', 'Prompt', 'Deny', or 'Unknown'.
    """
    base = r"SOFTWARE\Microsoft\Windows\CurrentVersion\CapabilityAccessManager\ConsentStore\webcam"
    pkg_val = "Unknown"
    nonpkg_val = "Unknown"
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, base, 0, winreg.KEY_READ) as root:
            try:
                with winreg.OpenKey(root, "NonPackaged", 0, winreg.KEY_READ) as npk:
                    val, _ = winreg.QueryValueEx(npk, "Value")
                    nonpkg_val = str(val)
            except OSError:
                pass
            idx = 0
            while True:
                try:
                    sub = winreg.EnumKey(root, idx)
                    idx += 1
                except OSError:
                    break
                if sub.lower().startswith(pfn_prefix.lower()):
                    try:
                        with winreg.OpenKey(root, sub, 0, winreg.KEY_READ) as pk:
                            val, _ = winreg.QueryValueEx(pk, "Value")
                            pkg_val = str(val)
                            break
                    except OSError:
                        pass
    except OSError:
        pass
    return pkg_val, nonpkg_val


def count_lingering_processes(names: list[str]) -> dict[str, int]:
    targets = {n.lower(): n for n in names}
    counts = {n: 0 for n in names}
    snap = _k32.CreateToolhelp32Snapshot(_TH32CS_SNAPPROCESS, 0)
    if snap == wintypes.HANDLE(-1).value:
        return counts
    try:
        pe = _PROCESSENTRY32W()
        pe.dwSize = ctypes.sizeof(pe)
        ok = _k32.Process32FirstW(snap, ctypes.byref(pe))
        while ok:
            k = pe.szExeFile.lower()
            if k in targets:
                counts[targets[k]] += 1
            ok = _k32.Process32NextW(snap, ctypes.byref(pe))
    finally:
        _k32.CloseHandle(snap)
    return counts


class H5HttpBridge:
    """Transient host-local HTTP server (0.0.0.0 -> guest host LAN IP) for .wsaau streams & JSON reports."""

    def __init__(self, streams_dir: Path) -> None:
        self.streams_dir = streams_dir
        self._lock = threading.Lock()
        self._reports: dict[str, list[dict]] = {}
        self._marks: dict[str, tuple[float, float]] = {}
        self._cv = threading.Condition(self._lock)

        parent = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, fmt: str, *args) -> None:
                pass

            def do_GET(self) -> None:
                name = Path(self.path.lstrip("/")).name
                f = parent.streams_dir / name
                if not f.is_file():
                    self.send_response(404)
                    self.end_headers()
                    return
                data = f.read_bytes()
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def do_POST(self) -> None:
                length = int(self.headers.get("Content-Length", "0"))
                raw = self.rfile.read(length) if length > 0 else b"{}"
                try:
                    obj = json.loads(raw.decode("utf-8"))
                except Exception:
                    obj = {"raw": raw.decode("utf-8", errors="replace")}
                key = self.path.lstrip("/") or "default"
                if "_mark_" in key:
                    cpu_ms = sample_crosvm_cpu_ms()
                    wall_ms = time.monotonic() * 1000.0
                    with parent._cv:
                        parent._marks[key] = (cpu_ms, wall_ms)
                else:
                    with parent._cv:
                        parent._reports.setdefault(key, []).append(obj)
                        parent._cv.notify_all()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                self.wfile.write(b'{"ok":true}')

        self._server = ThreadingHTTPServer(("0.0.0.0", 0), Handler)
        self.port = self._server.server_address[1]
        self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)

    def start(self) -> None:
        self._thread.start()

    def stop(self) -> None:
        self._server.shutdown()
        self._server.server_close()

    def clear(self, key: str) -> None:
        with self._cv:
            self._reports.pop(key, None)
            for mk in list(self._marks.keys()):
                if mk.startswith(f"{key}_mark_"):
                    self._marks.pop(mk, None)

    def stage_cpu_delta(self, key: str, stage: str) -> dict:
        with self._cv:
            a = self._marks.get(f"{key}_mark_{stage}_start")
            b = self._marks.get(f"{key}_mark_{stage}_done")
        if not a or not b:
            return {"crosvmCpuMs": 0.0, "crosvmWallMs": 0.0, "crosvmVcpuPct": 0.0}
        d_cpu = max(0.0, b[0] - a[0])
        d_wall = max(1.0, b[1] - a[1])
        return {
            "crosvmCpuMs": round(d_cpu, 2),
            "crosvmWallMs": round(d_wall, 2),
            "crosvmVcpuPct": round((100.0 * d_cpu) / d_wall, 2),
        }

    def wait_report(self, key: str, timeout: float = 90.0, min_count: int = 1) -> dict:
        deadline = time.monotonic() + timeout
        with self._cv:
            while len(self._reports.get(key, [])) < min_count:
                rem = deadline - time.monotonic()
                if rem <= 0:
                    raise RuntimeError(f"Timed out after {timeout}s waiting for guest report '{key}'")
                self._cv.wait(timeout=min(rem, 1.0))
            return self._reports[key][-1]

    def latest_report(self, key: str) -> dict | None:
        with self._cv:
            lst = self._reports.get(key)
            return lst[-1] if lst else None


def gen_stream(media_bridge_exe: Path, out_path: Path, codec: str, w: int, h: int, frames: int, fps: int) -> dict:
    proc = subprocess.run(
        [
            str(media_bridge_exe),
            "--gen-stream", str(out_path),
            "--codec", codec,
            "--width", str(w),
            "--height", str(h),
            "--frames", str(frames),
            "--fps", str(fps),
        ],
        capture_output=True,
        text=True,
        stdin=subprocess.DEVNULL,
        timeout=60,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"gen-stream failed ({codec} {w}x{h}): {proc.stderr or proc.stdout}")
    return json.loads(proc.stdout.strip().splitlines()[-1])


def inspect_png(png_path: Path, min_colors: int = 10) -> dict:
    info = h3.count_non_black(png_path)
    info["bytes"] = png_path.stat().st_size
    if info["width"] < 400 or info["height"] < 300:
        raise RuntimeError(f"Screenshot too small: {png_path} -> {info}")
    if info["non_black_ratio"] < 0.30 or info["distinct_quantized_colors"] < min_colors:
        raise RuntimeError(f"Screenshot looks blank/flat: {png_path} -> {info}")
    return info


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", required=True)
    parser.add_argument("--runtime-dir", required=True)
    parser.add_argument("--release-image-dir", required=True)
    parser.add_argument("--test-apk-dir", required=True)
    parser.add_argument("--cert-dir", required=True)
    parser.add_argument("--msix-dir", required=True)
    parser.add_argument("--log-dir", required=True)
    args = parser.parse_args()

    repo = Path(args.repo_root).resolve()
    runtime_dir = Path(args.runtime_dir).resolve()
    release_image_dir = Path(args.release_image_dir).resolve()
    test_apk_dir = Path(args.test_apk_dir).resolve()
    cert_dir = Path(args.cert_dir).resolve()
    msix_dir = Path(args.msix_dir).resolve()
    log_dir = Path(args.log_dir).resolve()
    log_dir.mkdir(parents=True, exist_ok=True)
    streams_dir = log_dir / "streams"
    streams_dir.mkdir(parents=True, exist_ok=True)

    g2.verify_medium_integrity_and_zero_adb()

    ctl_repo = repo / "host" / "ctl" / "bin" / "Release" / "x64" / "wsa-ctl.exe"
    daemon_repo = repo / "host" / "daemon" / "bin" / "Release" / "x64" / "wsa-daemon.exe"
    winhost_repo = repo / "host" / "window-host" / "bin" / "Release" / "x64" / "wsa-window-host.exe"
    media_repo = repo / "host" / "media-bridge" / "bin" / "Release" / "x64" / "wsa-media-bridge.exe"
    build_msix_ps1 = repo / "tools" / "msix" / "build-wsa-msix.ps1"
    install_msix_ps1 = repo / "tools" / "msix" / "install-wsa-msix.ps1"
    uninstall_msix_ps1 = repo / "tools" / "msix" / "uninstall-wsa-msix.ps1"
    probe_apk = test_apk_dir / "WsaMediaInputProbe.apk"

    for p in (ctl_repo, daemon_repo, winhost_repo, media_repo, probe_apk):
        if not p.is_file():
            raise RuntimeError(f"Required H5 input missing: {p}")

    # Strict display-path hygiene: ZERO Media Foundation / H.264 codec imports on display/daemon/ctl/crosvm PEs!
    mf_hits = g2.check_pe_no_mf_codecs([
        ctl_repo,
        daemon_repo,
        winhost_repo,
        runtime_dir / "crosvm.exe",
        runtime_dir / "gfxstream_backend.dll",
    ])
    if mf_hits:
        raise RuntimeError(f"Forbidden Media Foundation codec imports on display/core PEs: {mf_hits}")

    summary: dict = {"display_path_pe_mf_codec_imports": 0}

    # Pre-generate deterministic H.264 (1080p60 + 4K30) and HEVC (1080p60) test streams via Windows MF encoder
    print("[H5] Generating deterministic 1080p60 H.264, 4K30 H.264, and 1080p60 HEVC test bitstreams...", flush=True)
    summary["generated_streams"] = {
        "h264_1080p": gen_stream(media_repo, streams_dir / "h264_1080p.wsaau", "h264", 1920, 1080, 90, 60),
        "h264_4k": gen_stream(media_repo, streams_dir / "h264_4k.wsaau", "h264", 3840, 2160, 45, 30),
        "hevc_1080p": gen_stream(media_repo, streams_dir / "hevc_1080p.wsaau", "hevc", 1920, 1080, 60, 60),
    }

    # Build & sideload signed slim MSIX v1.12.0.0 (bundling wsa-media-bridge.exe + v1.12 image)
    print("[H5] Building signed slim MSIX v1.12.0.0 (H5 Media/Camera/Gamepad)...", flush=True)
    msix = h3.run_ps_json(
        build_msix_ps1,
        [
            "-Version", "1.12.0.0",
            "-ImageDir", str(release_image_dir),
            "-RuntimeDir", str(runtime_dir),
            "-CertDir", str(cert_dir),
            "-OutputDir", str(msix_dir),
        ],
        timeout=300.0,
    )
    if not msix.get("ok") or msix.get("signatureStatus") != "Valid" or msix.get("debugCrtDllCount", 1) != 0:
        raise RuntimeError(f"MSIX build validation failed: {msix}")
    summary["msix"] = msix

    h3.run_ps_json(uninstall_msix_ps1, [], timeout=120.0)
    inst = h3.run_ps_json(install_msix_ps1, ["-MsixPath", msix["msixPath"]], timeout=180.0)
    if not inst.get("ok"):
        raise RuntimeError(f"MSIX install failed: {inst}")

    ctl_alias = Path(os.environ["LOCALAPPDATA"]) / "Microsoft" / "WindowsApps" / "wsa-ctl.exe"
    if not ctl_alias.exists():
        raise RuntimeError(f"Missing MSIX AppExecutionAlias: {ctl_alias}")

    lan_ip = get_host_lan_ip()
    http_bridge = H5HttpBridge(streams_dir)
    http_bridge.start()
    guest_base_url = f"http://{lan_ip}:{http_bridge.port}"
    need_unpackaged_physical_cam = False
    pkg_cam_consent = "Unknown"
    nonpkg_cam_consent = "Unknown"

    try:
        # Boot packaged WSA & verify Protocol v1.12 + wsa-media-bridge.exe
        print("[H5] Booting packaged WSA MSIX v1.12.0.0 & installing WsaMediaInputProbe.apk...", flush=True)
        h3.run_ctl_json(ctl_alias, ["install-apk", str(probe_apk), "--no-launch"], timeout=240.0)
        time.sleep(3.0)  # allow post-install dex2oat/artd to settle before video timing benchmark
        st = h3.run_ctl_json(ctl_alias, ["status"], timeout=30.0)
        if int(st.get("protocolMinor", 0)) < 12:
            raise RuntimeError(f"Expected protocolMinor >= 12, got {st}")
        if int(st.get("mediaBridgePid", 0)) <= 0:
            raise RuntimeError(f"Expected running wsa-media-bridge.exe PID in status, got {st}")
        summary["daemon_status"] = {
            "protocolMinor": st.get("protocolMinor"),
            "mediaBridgePid": st.get("mediaBridgePid"),
            "packaged": st.get("packaged"),
            "osReadOnly": st.get("osReadOnly"),
        }

        media_st0 = h3.run_ctl_json(ctl_alias, ["media", "status"], timeout=20.0)
        print(f"[H5] Host media bridge capabilities: {json.dumps(media_st0)}", flush=True)
        summary["host_media_caps"] = media_st0

        # =====================================================================
        # PHASE 1: HARDWARE VIDEO DECODE (1080p60 H.264, 4K30 H.264, 1080p60 HEVC)
        # =====================================================================
        video_results = {}
        cases = [
            ("h264_1080p", "h264_1080p.wsaau", "video/avc", 1920, 1080, 60, 90, "h5-video-1080p.png"),
            ("h264_4k", "h264_4k.wsaau", "video/avc", 3840, 2160, 30, 45, "h5-video-4k.png"),
            ("hevc_1080p", "hevc_1080p.wsaau", "video/hevc", 1920, 1080, 60, 60, "h5-video-hevc.png"),
        ]
        for key, fname, mime, vw, vh, vfps, expected_frames, shot_name in cases:
            print(f"[H5] Phase 1 Video Benchmark: {key} ({mime} {vw}x{vh} @ {vfps}fps)...", flush=True)
            h3.run_ctl_json(ctl_alias, ["media", "reset-stats"], timeout=15.0)
            http_bridge.clear(f"video_{key}")
            launch_resp = h3.run_ctl_json(
                ctl_alias,
                [
                    "launch", "org.wsa.probe.mediainput",
                    "--width", "1280", "--height", "800", "--density", "240",
                    "--extra", "mode=video",
                    "--extra", f"tag={key}",
                    "--extra", f"videoMime={mime}",
                    "--extra", f"videoWidth={vw}",
                    "--extra", f"videoHeight={vh}",
                    "--extra", f"videoTargetFps={vfps}",
                    "--extra", f"videoUrl={guest_base_url}/{fname}",
                    "--extra", f"reportUrl={guest_base_url}/video_{key}",
                    "--wait-frame",
                ],
                timeout=90.0,
            )
            win_id = int(launch_resp["windowId"])
            try:
                rep = http_bridge.wait_report(f"video_{key}", timeout=120.0)
                if not rep.get("ok"):
                    raise RuntimeError(f"Video benchmark {key} failed: {rep}")
                hw = rep["hw"]
                sw = rep["sw"]
                if int(hw.get("decodedFrames", 0)) < expected_frames:
                    raise RuntimeError(f"{key} HW decoded too few frames: {hw}")
                hw_drop_pct = (100.0 * int(hw.get("droppedFrames", 0))) / max(1, int(hw.get("decodedFrames", 1)))
                hw["dropRatePct"] = round(hw_drop_pct, 2)
                sw_drop_pct = (100.0 * int(sw.get("droppedFrames", 0))) / max(1, int(sw.get("decodedFrames", 1)))
                sw["dropRatePct"] = round(sw_drop_pct, 2)
                if hw_drop_pct > 5.0:
                    raise RuntimeError(f"{key} HW drop rate too high ({hw_drop_pct:.2f}% > 5.0%): {hw}")
                if float(rep.get("checksumDiffPct", 100.0)) > 2.0:
                    raise RuntimeError(f"{key} HW vs SW pixel parity diverged: {rep}")

                # Verify real D3D11VA IMFDXGIBuffer GPU hardware surface usage on host!
                time.sleep(0.35)
                m_after = h3.run_ctl_json(ctl_alias, ["media", "status"], timeout=15.0)
                hw_surf = int(m_after["video"].get("hwSurfaceFrames", 0))
                if hw_surf < expected_frames:
                    raise RuntimeError(
                        f"{key} expected >= {expected_frames} real D3D11VA IMFDXGIBuffer frames, got {m_after['video']}"
                    )

                sw_cpu = http_bridge.stage_cpu_delta(f"video_{key}", "sw")
                hw_cpu = http_bridge.stage_cpu_delta(f"video_{key}", "hw")
                hwsurf_cpu = http_bridge.stage_cpu_delta(f"video_{key}", "hwsurf")
                sw.update(sw_cpu)
                hw.update(hw_cpu)
                if isinstance(rep.get("hwSurface"), dict):
                    rep["hwSurface"].update(hwsurf_cpu)

                if key == "h264_1080p":
                    wsa_codecs = {c["name"]: c for c in rep.get("wsaCodecs", [])}
                    for req_c in ("c2.wsa.avc.decoder", "c2.wsa.hevc.decoder", "c2.wsa.vp9.decoder", "c2.wsa.av1.decoder"):
                        if req_c not in wsa_codecs or not wsa_codecs[req_c].get("isHardwareAccelerated"):
                            raise RuntimeError(f"Missing or non-HW codec {req_c}: {wsa_codecs}")
                    summary["registered_hw_codecs"] = list(wsa_codecs.values())

                time.sleep(0.3)
                shot_path = log_dir / shot_name
                h3.run_ctl_json(ctl_alias, ["screenshot", str(win_id), str(shot_path)], timeout=20.0)
                shot_info = inspect_png(shot_path, min_colors=14)

                video_results[key] = {
                    "sw": sw,
                    "hw": hw,
                    "hwSurface": rep.get("hwSurface"),
                    "checksumDiffPct": rep.get("checksumDiffPct"),
                    "hostVideoStats": m_after["video"],
                    "screenshot": shot_info,
                }
                print(
                    f"[H5]   {key} PASS: SW={sw['fps']} fps (crosvm vCPU {sw['crosvmCpuMs']}ms / {sw['crosvmVcpuPct']}%) | "
                    f"HW={hw['fps']} fps (crosvm vCPU {hw['crosvmCpuMs']}ms / {hw['crosvmVcpuPct']}%, "
                    f"drop={hw['droppedFrames']}, D3D11VA surfaces={hw_surf}, "
                    f"hostAvgUs={m_after['video']['avgHostDecodeUs']}, parity={rep['checksumDiffPct']}%)",
                    flush=True,
                )
            finally:
                h3.run_ctl_raw(ctl_alias, ["close", str(win_id)], timeout=20.0)
                time.sleep(0.5)
        summary["video_benchmarks"] = video_results

        # =====================================================================
        # PHASE 2: WINDOWS CAMERA PASSTHROUGH (SYNTHETIC FALLBACK + PHYSICAL WEBCAM)
        # =====================================================================
        cam_st0 = h3.run_ctl_json(ctl_alias, ["camera", "status"], timeout=15.0)
        phys_count = int(cam_st0.get("physicalCount", 0))
        summary["host_cameras_detected"] = cam_st0.get("physicalCameras", [])

        pkg_cam_consent, nonpkg_cam_consent = query_windows_webcam_consent()
        summary["windows_webcam_consent"] = {
            "packagedMsix": pkg_cam_consent,
            "nonPackagedDesktop": nonpkg_cam_consent,
        }

        cam_modes_to_test = [("synthetic", "h5-camera-synthetic.png")]
        need_unpackaged_physical_cam = False
        if phys_count > 0:
            if pkg_cam_consent.lower() == "allow":
                cam_modes_to_test.append(("physical", "h5-camera-physical.png"))
            else:
                need_unpackaged_physical_cam = True
                print(
                    f"[H5] Note: Freshly sideloaded MSIX camera consent is '{pkg_cam_consent}' "
                    f"(OS privacy prompt requires interactive user approval on first physical capture). "
                    f"Testing synthetic Camera2 in packaged MSIX and physical '{cam_st0.get('physicalCameras', [{}])[0].get('name', 'webcam')}' "
                    f"via Medium-Integrity unpackaged runtime (NonPackaged='{nonpkg_cam_consent}').",
                    flush=True,
                )
        else:
            summary["physical_camera_boundary"] = "BLOCKED_NO_PHYSICAL_WEBCAM_ATTACHED"

        cam_results = {}
        perm_granted = False
        for cmode, shot_name in cam_modes_to_test:
            print(f"[H5] Phase 2 Camera2 Test: mode={cmode}...", flush=True)
            h3.run_ctl_json(ctl_alias, ["media", "reset-stats"], timeout=15.0)
            h3.run_ctl_json(ctl_alias, ["camera", "set-mode", cmode], timeout=15.0)
            http_bridge.clear(f"cam_{cmode}")
            launch_resp = h3.run_ctl_json(
                ctl_alias,
                [
                    "launch", "org.wsa.probe.mediainput",
                    "--width", "960", "--height", "720", "--density", "200",
                    "--extra", "mode=camera",
                    "--extra", f"tag=cam_{cmode}",
                    "--extra", f"reportUrl={guest_base_url}/cam_{cmode}",
                    "--wait-frame",
                ],
                timeout=90.0,
            )
            win_id = int(launch_resp["windowId"])
            try:
                if not perm_granted:
                    # Handle Android 17 runtime CAMERA permission dialog cleanly (lock-screen safe)
                    time.sleep(1.5)
                    perm_shot = log_dir / "h5-camera-perm-dialog.png"
                    h3.run_ctl_json(ctl_alias, ["screenshot", str(win_id), str(perm_shot)], timeout=20.0)
                    # Focus & activate first dialog button ("While using the app") via keyboard navigation
                    # then fall back to center dialog button tap if needed
                    for attempt in range(4):
                        if http_bridge.latest_report(f"cam_{cmode}") is not None:
                            break
                        if attempt == 0:
                            # DPAD_DOWN / TAB selects "While using the app", ENTER confirms
                            h3.run_ctl_raw(ctl_alias, ["key", str(win_id), "61"], timeout=10.0)
                            time.sleep(0.25)
                            h3.run_ctl_raw(ctl_alias, ["key", str(win_id), "66"], timeout=10.0)
                        elif attempt == 1:
                            # Material You centered dialog: "While using the app" around y=53%..57%
                            h3.run_ctl_raw(ctl_alias, ["tap", str(win_id), "480", "395"], timeout=10.0)
                        elif attempt == 2:
                            h3.run_ctl_raw(ctl_alias, ["tap", str(win_id), "480", "435"], timeout=10.0)
                        else:
                            h3.run_ctl_raw(ctl_alias, ["tap", str(win_id), "480", "360"], timeout=10.0)
                        time.sleep(2.5)
                    perm_granted = True

                rep = http_bridge.wait_report(f"cam_{cmode}", timeout=45.0)
                if not rep.get("ok"):
                    raise RuntimeError(f"Camera2 ({cmode}) failed: {rep}")
                if int(rep.get("yuvFrames", 0)) < 12 or not rep.get("jpegValid"):
                    raise RuntimeError(f"Camera2 ({cmode}) frame/JPEG check failed: {rep}")
                if cmode == "synthetic" and float(rep.get("maxMotionDelta", 0.0)) < 0.5:
                    raise RuntimeError(f"Synthetic camera motion delta too low: {rep}")

                time.sleep(0.5)
                shot_path = log_dir / shot_name
                h3.run_ctl_json(ctl_alias, ["screenshot", str(win_id), str(shot_path)], timeout=20.0)
                shot_info = inspect_png(shot_path, min_colors=8 if cmode == "physical" else 14)

                cam_during = h3.run_ctl_json(ctl_alias, ["camera", "status"], timeout=15.0)
                if cmode == "synthetic" and int(cam_during.get("syntheticFrames", 0)) < 12:
                    raise RuntimeError(f"Host syntheticFrames < 12: {cam_during}")
                if cmode == "physical" and int(cam_during.get("physicalFrames", 0)) < 12:
                    raise RuntimeError(f"Host physicalFrames < 12: {cam_during}")

                cam_results[cmode] = {
                    "guestReport": rep,
                    "hostStatusDuring": cam_during,
                    "screenshot": shot_info,
                }
                print(
                    f"[H5]   Camera2 ({cmode}) PASS: yuvFrames={rep['yuvFrames']} "
                    f"jpeg={rep['jpegWidth']}x{rep['jpegHeight']} ({rep['jpegBytes']}B) "
                    f"hostSource={cam_during.get('activeSource')} device='{cam_during.get('activeDeviceName')}'",
                    flush=True,
                )
            finally:
                h3.run_ctl_raw(ctl_alias, ["close", str(win_id)], timeout=20.0)
                time.sleep(1.0)
                cam_after = h3.run_ctl_json(ctl_alias, ["camera", "status"], timeout=15.0)
                if cam_after.get("activeStreaming"):
                    raise RuntimeError(f"Camera failed to release on close: {cam_after}")
                if cmode in cam_results:
                    cam_results[cmode]["releasedAfterClose"] = True

        # Verify camera set-mode disabled does not cause a VSOCK/thread storm
        print("[H5] Phase 2 Camera2 Disabled-Mode Anti-Storm Check...", flush=True)
        h3.run_ctl_json(ctl_alias, ["media", "reset-stats"], timeout=15.0)
        h3.run_ctl_json(ctl_alias, ["camera", "set-mode", "disabled"], timeout=15.0)
        syslog_candidates = sorted(
            (Path(os.environ["LOCALAPPDATA"]) / "Packages").glob("Org.Wsa.Whp.Subsystem_*/LocalState/logs/main_syslog.log")
        )
        def _count_cam_vsock_connects() -> int:
            if not syslog_candidates or not syslog_candidates[0].exists():
                return 0
            txt = syslog_candidates[0].read_text(encoding="utf-8", errors="ignore")
            return sum(
                1 for ln in txt.splitlines()
                if "host port: 22359" in ln and "Received connection request" in ln
            )

        vsock_before = _count_cam_vsock_connects()
        dis_launch = h3.run_ctl_json(
            ctl_alias,
            [
                "launch", "org.wsa.probe.mediainput",
                "--width", "960", "--height", "720", "--density", "200",
                "--extra", "mode=camera",
                "--extra", "tag=cam_disabled",
                "--extra", f"reportUrl={guest_base_url}/cam_disabled",
                "--wait-frame",
            ],
            timeout=90.0,
        )
        dis_wid = int(dis_launch["windowId"])
        try:
            time.sleep(2.2)
            cam_dis_st = h3.run_ctl_json(ctl_alias, ["camera", "status"], timeout=15.0)
            if cam_dis_st.get("activeStreaming"):
                raise RuntimeError(f"Disabled camera unexpectedly activeStreaming: {cam_dis_st}")
            if int(cam_dis_st.get("syntheticFrames", 0)) != 0 or int(cam_dis_st.get("physicalFrames", 0)) != 0:
                raise RuntimeError(f"Disabled camera emitted frames: {cam_dis_st}")
        finally:
            h3.run_ctl_raw(ctl_alias, ["close", str(dis_wid)], timeout=20.0)
            time.sleep(0.5)
        vsock_delta = _count_cam_vsock_connects() - vsock_before
        if vsock_delta > 12:
            raise RuntimeError(f"Camera disabled-mode VSOCK storm detected: delta={vsock_delta} port-22359 connections")
        cam_results["disabled_anti_storm"] = {
            "ok": True,
            "port22359ConnectsDelta": vsock_delta,
            "activeStreaming": False,
        }
        print(f"[H5]   Camera2 (disabled anti-storm) PASS: port-22359 connects delta={vsock_delta}", flush=True)

        h3.run_ctl_json(ctl_alias, ["camera", "set-mode", "auto"], timeout=15.0)
        summary["camera"] = cam_results

        # =====================================================================
        # PHASE 3: GAMEPAD PASSTHROUGH & DUAL-WINDOW ZERO-LEAKAGE ISOLATION
        # =====================================================================
        print("[H5] Phase 3 Gamepad Probe & Dual-Window Zero-Leakage Isolation...", flush=True)
        gp_st0 = h3.run_ctl_json(ctl_alias, ["gamepad", "status"], timeout=15.0)
        summary["gamepad_hardware_probe"] = gp_st0
        if int(gp_st0.get("connectedCount", 0)) == 0:
            summary["physical_gamepad_boundary"] = (
                "BLOCKED_NO_PHYSICAL_GAMEPAD_CONNECTED (XInput/DirectInput probed cleanly: 0 controllers attached; "
                "end-to-end Protocol v1.12 SOURCE_GAMEPAD/SOURCE_JOYSTICK & dual-window isolation verified via host bridge injection)"
            )

        http_bridge.clear("gp_win1")
        http_bridge.clear("gp_win2")
        w1_resp = h3.run_ctl_json(
            ctl_alias,
            [
                "launch", "org.wsa.probe.mediainput",
                "--activity", ".MainActivity",
                "--width", "840", "--height", "620", "--density", "200",
                "--extra", "mode=gamepad",
                "--extra", "tag=WIN1",
                "--extra", f"reportUrl={guest_base_url}/gp_win1",
                "--wait-frame",
            ],
            timeout=90.0,
        )
        win1 = int(w1_resp["windowId"])
        w2_resp = h3.run_ctl_json(
            ctl_alias,
            [
                "launch", "org.wsa.probe.mediainput",
                "--activity", ".SecondaryActivity",
                "--width", "840", "--height", "620", "--density", "200",
                "--extra", "mode=gamepad",
                "--extra", "tag=WIN2",
                "--extra", f"reportUrl={guest_base_url}/gp_win2",
                "--wait-frame",
            ],
            timeout=90.0,
        )
        win2 = int(w2_resp["windowId"])
        try:
            http_bridge.wait_report("gp_win1", timeout=30.0)
            http_bridge.wait_report("gp_win2", timeout=30.0)

            # Focus WIN1 only
            h3.run_ctl_json(ctl_alias, ["focus", str(win1), "true"], timeout=15.0)
            time.sleep(0.3)

            # Verify unfocused WIN2 strictly rejects gamepad input!
            rc_rej, out_rej, _ = h3.run_ctl_raw(
                ctl_alias, ["gamepad", "button", str(win2), "a", "tap"], timeout=15.0
            )
            if rc_rej == 0:
                raise RuntimeError(f"Expected unfocused window {win2} to reject gamepad button, got: {out_rej}")

            # Send 6 buttons + JSON motion + fast binary motion (kind=4) to WIN1
            for btn in ("a", "b", "x", "y", "l1", "r1", "start", "dpad_up"):
                h3.run_ctl_json(ctl_alias, ["gamepad", "button", str(win1), btn, "tap"], timeout=15.0)
            h3.run_ctl_json(
                ctl_alias,
                ["gamepad", "axes", str(win1), "--lx", "0.75", "--ly", "-0.50", "--rx", "-0.40", "--ry", "0.60", "--lt", "0.80", "--rt", "0.35"],
                timeout=15.0,
            )
            h3.run_ctl_json(
                ctl_alias,
                ["gamepad", "axes", str(win1), "--lx", "0.85", "--ly", "-0.65", "--rx", "0.50", "--ry", "-0.25", "--lt", "0.90", "--rt", "0.70", "--hat-x", "1.0", "--fast"],
                timeout=15.0,
            )
            time.sleep(0.5)
            gp1_phase1 = http_bridge.latest_report("gp_win1")
            gp2_phase1 = http_bridge.latest_report("gp_win2")
            if not gp1_phase1 or int(gp1_phase1.get("buttonDownCount", 0)) < 8 or int(gp1_phase1.get("motionCount", 0)) < 2:
                raise RuntimeError(f"WIN1 did not receive all gamepad events: {gp1_phase1}")
            if abs(float(gp1_phase1.get("axisX", 0.0)) - 0.85) > 0.05 or abs(float(gp1_phase1.get("axisLTrigger", 0.0)) - 0.90) > 0.05:
                raise RuntimeError(f"WIN1 fast binary gamepad axes mismatch: {gp1_phase1}")
            if not gp2_phase1 or int(gp2_phase1.get("buttonDownCount", 0)) != 0 or int(gp2_phase1.get("motionCount", 0)) != 0:
                raise RuntimeError(f"Cross-window gamepad leakage into unfocused WIN2: {gp2_phase1}")

            gp1_shot = log_dir / "h5-gamepad-win1.png"
            h3.run_ctl_json(ctl_alias, ["screenshot", str(win1), str(gp1_shot)], timeout=20.0)
            gp1_shot_info = inspect_png(gp1_shot, min_colors=10)

            # Hold button A down while sticks/triggers are still deflected at (0.85, -0.65, LT=0.90, RT=0.70),
            # then switch focus to WIN2 and verify WIN1 automatically receives UP:KEYCODE_BUTTON_A and neutral (0,0) axes!
            h3.run_ctl_json(ctl_alias, ["gamepad", "button", str(win1), "a", "down"], timeout=15.0)
            time.sleep(0.35)
            gp1_held = http_bridge.latest_report("gp_win1")
            if int(gp1_held["buttonDownCount"]) != int(gp1_phase1["buttonDownCount"]) + 1 or int(gp1_held["buttonUpCount"]) != int(gp1_phase1["buttonUpCount"]):
                raise RuntimeError(f"WIN1 did not register held button A down: before={gp1_phase1} held={gp1_held}")

            w1_down_before_blur = int(gp1_held["buttonDownCount"])
            w1_up_before_blur = int(gp1_held["buttonUpCount"])
            w1_mot_before_blur = int(gp1_held["motionCount"])
            h3.run_ctl_json(ctl_alias, ["focus", str(win2), "true"], timeout=15.0)
            time.sleep(0.5)

            gp1_after_blur = http_bridge.latest_report("gp_win1")
            if int(gp1_after_blur["buttonUpCount"]) != w1_up_before_blur + 1:
                raise RuntimeError(f"Held button A was NOT auto-released on WIN1 blur: before={gp1_held} after={gp1_after_blur}")
            if not gp1_after_blur.get("buttonLog") or gp1_after_blur["buttonLog"][-1] != "UP:KEYCODE_BUTTON_A":
                raise RuntimeError(f"Expected UP:KEYCODE_BUTTON_A at tail of WIN1 buttonLog: {gp1_after_blur.get('buttonLog')}")
            if (
                abs(float(gp1_after_blur.get("axisX", 1.0))) > 0.001
                or abs(float(gp1_after_blur.get("axisY", 1.0))) > 0.001
                or abs(float(gp1_after_blur.get("axisZ", 1.0))) > 0.001
                or abs(float(gp1_after_blur.get("axisRz", 1.0))) > 0.001
                or abs(float(gp1_after_blur.get("axisLTrigger", 1.0))) > 0.001
                or abs(float(gp1_after_blur.get("axisRTrigger", 1.0))) > 0.001
                or int(gp1_after_blur["motionCount"]) != w1_mot_before_blur + 1
            ):
                raise RuntimeError(f"Deflected sticks/triggers did NOT auto-reset to 0.0 on WIN1 blur: {gp1_after_blur}")

            # Now send WIN2 events and verify WIN1 stays completely frozen (0 cross-window leakage!)
            w1_down_before = int(gp1_after_blur["buttonDownCount"])
            w1_up_before = int(gp1_after_blur["buttonUpCount"])
            w1_mot_before = int(gp1_after_blur["motionCount"])

            for btn in ("y", "x", "r1", "select"):
                h3.run_ctl_json(ctl_alias, ["gamepad", "button", str(win2), btn, "tap"], timeout=15.0)
            h3.run_ctl_json(
                ctl_alias,
                ["gamepad", "axes", str(win2), "--lx", "-0.90", "--ly", "0.45", "--lt", "0.25", "--rt", "0.95", "--fast"],
                timeout=15.0,
            )
            time.sleep(0.5)
            gp1_phase2 = http_bridge.latest_report("gp_win1")
            gp2_phase2 = http_bridge.latest_report("gp_win2")
            if (
                int(gp1_phase2["buttonDownCount"]) != w1_down_before
                or int(gp1_phase2["buttonUpCount"]) != w1_up_before
                or int(gp1_phase2["motionCount"]) != w1_mot_before
            ):
                raise RuntimeError(f"Cross-window gamepad leakage back into WIN1: before=({w1_down_before},{w1_up_before},{w1_mot_before}) after={gp1_phase2}")
            if int(gp2_phase2.get("buttonDownCount", 0)) < 4 or int(gp2_phase2.get("motionCount", 0)) < 1:
                raise RuntimeError(f"WIN2 did not receive gamepad events after focus switch: {gp2_phase2}")
            if abs(float(gp2_phase2.get("axisX", 0.0)) - (-0.90)) > 0.05 or abs(float(gp2_phase2.get("axisRTrigger", 0.0)) - 0.95) > 0.05:
                raise RuntimeError(f"WIN2 fast binary gamepad axes mismatch: {gp2_phase2}")

            gp2_shot = log_dir / "h5-gamepad-win2.png"
            h3.run_ctl_json(ctl_alias, ["screenshot", str(win2), str(gp2_shot)], timeout=20.0)
            gp2_shot_info = inspect_png(gp2_shot, min_colors=10)

            summary["gamepad_isolation"] = {
                "unfocused_rejected": True,
                "focus_switch_auto_release": {
                    "buttonUpDelta": int(gp1_after_blur["buttonUpCount"]) - w1_up_before_blur,
                    "lastButtonEvent": gp1_after_blur["buttonLog"][-1],
                    "axesResetToZero": True,
                    "motionDelta": int(gp1_after_blur["motionCount"]) - w1_mot_before_blur,
                },
                "win1_phase1": gp1_phase1,
                "win2_phase1_leakage": {
                    "buttonDownCount": gp2_phase1["buttonDownCount"],
                    "motionCount": gp2_phase1["motionCount"],
                },
                "win1_phase2_leakage": {
                    "buttonDelta": int(gp1_phase2["buttonDownCount"]) - w1_down_before,
                    "buttonUpDelta": int(gp1_phase2["buttonUpCount"]) - w1_up_before,
                    "motionDelta": int(gp1_phase2["motionCount"]) - w1_mot_before,
                },
                "win2_phase2": gp2_phase2,
                "win1_screenshot": gp1_shot_info,
                "win2_screenshot": gp2_shot_info,
            }
            print("[H5]   Gamepad Dual-Window Isolation & Focus-Switch Auto-Release PASS (0 cross-window leakage!)", flush=True)
        finally:
            h3.run_ctl_raw(ctl_alias, ["close", str(win2)], timeout=20.0)
            h3.run_ctl_raw(ctl_alias, ["close", str(win1)], timeout=20.0)

        # Graceful daemon shutdown
        h3.run_ctl_raw(ctl_alias, ["shutdown"], timeout=30.0)
        time.sleep(2.0)
    except Exception:
        http_bridge.stop()
        raise
    finally:
        uninst = h3.run_ps_json(uninstall_msix_ps1, [], timeout=120.0)
        summary["uninstall_cleanup"] = uninst

    # =========================================================================
    # PHASE 2b (if fresh MSIX consent was 'Prompt'): UNPACKAGED MEDIUM-INTEGRITY
    # PHYSICAL WEBCAM VERIFICATION (0 manual clicks, 0 OS consent bypass!)
    # =========================================================================
    if need_unpackaged_physical_cam:
        if nonpkg_cam_consent.lower() != "allow":
            summary["physical_camera_boundary"] = (
                f"BLOCKED_WINDOWS_PRIVACY_CONSENT (packaged={pkg_cam_consent}, nonPackaged={nonpkg_cam_consent}; "
                f"grant Windows Settings -> Privacy & security -> Camera to verify physical webcam)"
            )
            http_bridge.stop()
        else:
            print("[H5] Phase 2b Physical Webcam Test (Medium-Integrity unpackaged runtime, 0 popups)...", flush=True)
            phys_disks = log_dir / "phys-cam-disks"
            if phys_disks.exists():
                shutil.rmtree(phys_disks, ignore_errors=True)
            g2.prepare_sparse_disks(release_image_dir, phys_disks)
            phys_pipe = rf"\\.\pipe\WsaDaemonH5Cam_{uuid.uuid4().hex[:8]}"
            phys_vm_logs = log_dir / "phys-cam-vm"
            phys_vm_logs.mkdir(parents=True, exist_ok=True)
            dproc = subprocess.Popen(
                [
                    str(daemon_repo),
                    "--runtime-dir", str(runtime_dir),
                    "--image-dir", str(release_image_dir),
                    "--disk-dir", str(phys_disks),
                    "--log-dir", str(phys_vm_logs),
                    "--window-host", str(winhost_repo),
                    "--daemon-pipe", phys_pipe,
                ],
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            try:
                for _ in range(90):
                    if dproc.poll() is not None:
                        raise RuntimeError(f"Unpackaged daemon exited early rc={dproc.returncode}")
                    rc_s, out_s, _ = h3.run_ctl_raw(ctl_repo, ["--daemon-pipe", phys_pipe, "status"], timeout=15.0)
                    if rc_s == 0 and '"ready":true' in out_s:
                        break
                    time.sleep(1.5)
                else:
                    raise TimeoutError("Timed out waiting for unpackaged daemon ready=true")

                h3.run_ctl_json(ctl_repo, ["--daemon-pipe", phys_pipe, "install-apk", str(probe_apk), "--no-launch"], timeout=120.0)
                h3.run_ctl_json(ctl_repo, ["--daemon-pipe", phys_pipe, "media", "reset-stats"], timeout=15.0)
                h3.run_ctl_json(ctl_repo, ["--daemon-pipe", phys_pipe, "camera", "set-mode", "physical"], timeout=15.0)
                http_bridge.clear("cam_physical")
                lresp = h3.run_ctl_json(
                    ctl_repo,
                    [
                        "--daemon-pipe", phys_pipe,
                        "launch", "org.wsa.probe.mediainput",
                        "--width", "960", "--height", "720", "--density", "200",
                        "--extra", "mode=camera",
                        "--extra", "tag=cam_physical",
                        "--extra", f"reportUrl={guest_base_url}/cam_physical",
                        "--wait-frame",
                    ],
                    timeout=90.0,
                )
                wid = int(lresp["windowId"])
                try:
                    time.sleep(1.5)
                    for attempt in range(4):
                        if http_bridge.latest_report("cam_physical") is not None:
                            break
                        if attempt == 0:
                            h3.run_ctl_raw(ctl_repo, ["--daemon-pipe", phys_pipe, "key", str(wid), "61"], timeout=10.0)
                            time.sleep(0.25)
                            h3.run_ctl_raw(ctl_repo, ["--daemon-pipe", phys_pipe, "key", str(wid), "66"], timeout=10.0)
                        elif attempt == 1:
                            h3.run_ctl_raw(ctl_repo, ["--daemon-pipe", phys_pipe, "tap", str(wid), "480", "395"], timeout=10.0)
                        elif attempt == 2:
                            h3.run_ctl_raw(ctl_repo, ["--daemon-pipe", phys_pipe, "tap", str(wid), "480", "435"], timeout=10.0)
                        else:
                            h3.run_ctl_raw(ctl_repo, ["--daemon-pipe", phys_pipe, "tap", str(wid), "480", "360"], timeout=10.0)
                        time.sleep(2.5)

                    rep = http_bridge.wait_report("cam_physical", timeout=45.0)
                    if not rep.get("ok") or int(rep.get("yuvFrames", 0)) < 12 or not rep.get("jpegValid"):
                        raise RuntimeError(f"Unpackaged physical Camera2 failed: {rep}")
                    time.sleep(0.5)
                    shot_path = log_dir / "h5-camera-physical.png"
                    h3.run_ctl_json(ctl_repo, ["--daemon-pipe", phys_pipe, "screenshot", str(wid), str(shot_path)], timeout=20.0)
                    shot_info = inspect_png(shot_path, min_colors=8)
                    cam_during = h3.run_ctl_json(ctl_repo, ["--daemon-pipe", phys_pipe, "camera", "status"], timeout=15.0)
                    if int(cam_during.get("physicalFrames", 0)) < 12:
                        raise RuntimeError(f"Host physicalFrames < 12: {cam_during}")
                    summary["camera"]["physical"] = {
                        "runtimeMode": "unpackaged_medium_integrity_nonpackaged_allow",
                        "packagedMsixConsentNote": f"Fresh MSIX sideload had OS consent='{pkg_cam_consent}'; physical webcam verified cleanly under NonPackaged='{nonpkg_cam_consent}' without tampering OS ConsentStore",
                        "guestReport": rep,
                        "hostStatusDuring": cam_during,
                        "screenshot": shot_info,
                    }
                    print(
                        f"[H5]   Camera2 (physical/unpackaged) PASS: yuvFrames={rep['yuvFrames']} "
                        f"jpeg={rep['jpegWidth']}x{rep['jpegHeight']} ({rep['jpegBytes']}B) "
                        f"hostSource={cam_during.get('activeSource')} device='{cam_during.get('activeDeviceName')}'",
                        flush=True,
                    )
                finally:
                    h3.run_ctl_raw(ctl_repo, ["--daemon-pipe", phys_pipe, "close", str(wid)], timeout=20.0)
                    time.sleep(1.0)
                    cam_after = h3.run_ctl_json(ctl_repo, ["--daemon-pipe", phys_pipe, "camera", "status"], timeout=15.0)
                    if cam_after.get("activeStreaming"):
                        raise RuntimeError(f"Physical camera failed to release on close: {cam_after}")
                    if "physical" in summary["camera"]:
                        summary["camera"]["physical"]["releasedAfterClose"] = True
            finally:
                h3.run_ctl_raw(ctl_repo, ["--daemon-pipe", phys_pipe, "shutdown"], timeout=30.0)
                try:
                    dproc.wait(timeout=15)
                except Exception:
                    dproc.kill()
                http_bridge.stop()
                shutil.rmtree(phys_disks, ignore_errors=True)
    else:
        http_bridge.stop()

    time.sleep(1.0)
    lingering = count_lingering_processes(
        ["adb.exe", "crosvm.exe", "wsa-daemon.exe", "wsa-window-host.exe", "wsa-media-bridge.exe"]
    )
    summary["lingering_processes"] = lingering
    if any(v > 0 for v in lingering.values()):
        raise RuntimeError(f"Lingering processes after H5 teardown: {lingering}")

    summary["result"] = "PASS"
    out_json = log_dir / "h5-summary.json"
    out_json.write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(f"WHP H5 ACCEPTANCE PASSED ({out_json})", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
