#!/usr/bin/env python3
"""
WHP G4 ARM64 (arm64-v8a) Binary Translation & 3-Way Same-Source Performance Benchmark Runner
(Medium Integrity, 0 ADB, Lock-Screen / Display-Off Safe).

Verifies end-to-end on Windows 11 x64 WHP + crosvm + virtio-gpu/gfxstream zero-copy:
1. Packaging & ELF64 ABI Purity Audit:
   - WsaBenchX86_64.apk contains ONLY lib/x86_64/libwsa_bench_jni.so (ELF64 EM_X86_64=62)
   - WsaBenchArm64.apk contains ONLY lib/arm64-v8a/libwsa_bench_jni.so (ELF64 EM_AARCH64=183)
   - WsaArm64Showcase.apk contains ONLY lib/arm64-v8a/libwsa_bench_jni.so + libwsa_arm64_cli_exec.so (EM_AARCH64=183)
2. Host Native Windows x64 Baseline Benchmark (wsa-bench-host.exe):
   - 5-kernel CPU compute (int_branch, fp32_gemm_256, fp64_gemm_192, simd_f32x4, lz_sha256)
   - 3D D3D11 hardware rendering at 60 Hz & 120 Hz (1280x720, same 27-cube scene & 8-harmonic shader)
   - Startup latency & Working Set MB
3. Guest ARM64 NativeBridge + GKI 6.18.32 binfmt_misc Runtime Verification:
   - WsaBridge Hello & status report guestSupportedAbis="x86_64,arm64-v8a" & guestNativeBridge="libndk_translation.so"
   - /proc/sys/fs/binfmt_misc/arm64_exe & arm64_dyn registered and enabled
4. 3-Way Same-Source Benchmark (Host Windows x64 vs WSA x86_64 vs WSA + arm64-v8a):
   - Cold/Warm launch latency (ms), guest process RSS (MB), host crosvm Working Set delta (MB)
   - 60 Hz & 120 Hz 3D zero-copy FPS, cross-process GPU handoff P50/P95 (ms), host CPU %, VRAM MB, 0 CPU copy bytes
   - 5-kernel CPU throughput, ARM64 translation efficiency (% vs WSA x86_64 and % vs Host x64), JIT cold first-iter warmup (ms), and cross-ISA checksum / SHA-256 parity
   - ARM64 Vulkan passthrough (libvulkan.so -> libndk_translation_proxy_libvulkan.so -> vulkan.ranchu + AHardwareBuffer)
5. Interactive Pure-ARM64 App (WsaArm64Showcase.apk) Real-User Simulation (Lock-Screen Safe via wsa-ctl):
   - Start Menu shortcut & dual-size .ico generation via install-apk
   - UI button clicks: NEON Physics, standalone EM_AARCH64 child process execution via GKI binfmt_misc, Vulkan Ranchu check
   - Mixed English + Chinese UTF-8 IME text input ("你好ARM64转译2026") hashed in ARM64 C++ (SHA-256 + zlib CRC32) updating 3D tint
   - 3D viewport drag-orbit + mouse-wheel scroll zoom + live dynamic resize (1280x720 -> 1600x960) + zero-copy GPU screenshots
6. Security & Teardown: Medium Integrity (S-1-16-8192), 0 ADB, 0 MF codecs, SELinux Enforcing, 0 AVC denials, 0 crashes, 0 lingering processes, work-disks cleaned.
"""
from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import uuid
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import whp_g2_runner as g2  # noqa: E402
import whp_g3_runner as g3  # noqa: E402
import whp_g3b_runner as g3b  # noqa: E402

EM_X86_64 = 62
EM_AARCH64 = 183


def audit_apk_elf_abis(apk_path: Path, expected_abi_dir: str, expected_machine: int, expected_libs: list[str]) -> dict:
    if not apk_path.is_file():
        raise RuntimeError(f"Missing APK: {apk_path}")
    found_libs: list[str] = []
    with zipfile.ZipFile(apk_path, "r") as zf:
        for info in zf.infolist():
            fn = info.filename
            if not fn.startswith("lib/"):
                continue
            parts = fn.split("/")
            if len(parts) != 3:
                raise RuntimeError(f"{apk_path.name}: unexpected lib entry {fn}")
            abi_dir, so_name = parts[1], parts[2]
            if abi_dir != expected_abi_dir:
                raise RuntimeError(
                    f"{apk_path.name}: forbidden ABI directory {abi_dir!r} in {fn} (expected ONLY {expected_abi_dir!r})"
                )
            raw = zf.read(fn)
            if len(raw) < 64 or raw[:4] != b"\x7fELF" or raw[4] != 2 or raw[5] != 1:
                raise RuntimeError(f"{apk_path.name}:{fn} is not a 64-bit LSB ELF")
            e_machine = struct.unpack("<H", raw[18:20])[0]
            if e_machine != expected_machine:
                raise RuntimeError(
                    f"{apk_path.name}:{fn} has ELF machine {e_machine}, expected {expected_machine}"
                )
            found_libs.append(so_name)
    for req in expected_libs:
        if req not in found_libs:
            raise RuntimeError(f"{apk_path.name}: missing expected library {req} (found={found_libs})")
    return {"apk": apk_path.name, "abi": expected_abi_dir, "elf_machine": expected_machine, "libs": sorted(found_libs)}


def call_ui_pipe(ui_pipe: str, payload: dict, timeout_sec: float = 10.0) -> dict:
    raw = (json.dumps(payload) + "\n").encode("utf-8")
    deadline = time.perf_counter() + timeout_sec
    last_err = None
    while time.perf_counter() < deadline:
        try:
            with open(ui_pipe, "r+b", buffering=0) as f:
                f.write(raw)
                resp_bytes = bytearray()
                while True:
                    ch = f.read(1)
                    if not ch or ch == b"\n":
                        break
                    resp_bytes.extend(ch)
                return json.loads(resp_bytes.decode("utf-8"))
        except OSError as exc:
            last_err = exc
            time.sleep(0.1)
    raise RuntimeError(f"Timed out calling UI pipe {ui_pipe}: {last_err}")


def get_pids_cpu_100ns(pids: list[int]) -> int:
    PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
    k32 = ctypes.windll.kernel32
    total = 0
    for pid in pids:
        if pid <= 0:
            continue
        h = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
        if not h:
            continue
        try:
            c_ft = ctypes.wintypes.FILETIME()
            e_ft = ctypes.wintypes.FILETIME()
            k_ft = ctypes.wintypes.FILETIME()
            u_ft = ctypes.wintypes.FILETIME()
            if k32.GetProcessTimes(h, ctypes.byref(c_ft), ctypes.byref(e_ft), ctypes.byref(k_ft), ctypes.byref(u_ft)):
                kt = (k_ft.dwHighDateTime << 32) | k_ft.dwLowDateTime
                ut = (u_ft.dwHighDateTime << 32) | u_ft.dwLowDateTime
                total += kt + ut
        finally:
            k32.CloseHandle(h)
    return total


def find_process_pids_by_name(exe_name: str) -> list[int]:
    out = subprocess.check_output(["tasklist.exe", "/FI", f"IMAGENAME eq {exe_name}", "/FO", "CSV", "/NH"], text=True)
    pids = []
    for ln in out.splitlines():
        ln = ln.strip()
        if not ln or not ln.startswith('"'):
            continue
        cols = [c.strip('"') for c in ln.split('","')]
        if len(cols) >= 2 and cols[0].lower() == exe_name.lower():
            try:
                pids.append(int(cols[1]))
            except ValueError:
                pass
    return pids


def count_non_black_and_colorful_pixels(png_path: Path) -> dict:
    w, h, rows = g3b.decode_png_rgba_rows(png_path)
    bpp = len(rows[0]) // w
    total = 0
    non_black = 0
    colorful = 0
    for y in range(0, h, 2):
        row = rows[y]
        for x in range(0, w, 2):
            off = x * bpp
            r, g, b = row[off], row[off + 1], row[off + 2]
            total += 1
            if r > 8 or g > 8 or b > 8:
                non_black += 1
            if max(r, g, b) - min(r, g, b) > 35 and max(r, g, b) > 60:
                colorful += 1
    return {
        "width": w,
        "height": h,
        "non_black_ratio": round(non_black / max(1, total), 4),
        "colorful_3d_ratio": round(colorful / max(1, total), 4),
    }


def dump_activity_controls(console: g2.GuestConsoleDriver, pkg_name: str) -> dict[str, tuple[int, int]]:
    """
    Parses `dumpsys activity <pkg_name>` View Hierarchy to compute exact window-space
    (cx, cy) pixel centers of Buttons and EditTexts on secondary displays (displayId != 0),
    even while GLSurfaceView renders continuously at 120 Hz (where uiautomator waitForIdle fails).
    """
    raw = console.run_sh(f"su 0 dumpsys activity {pkg_name}")
    lines = raw.splitlines()
    in_vh = False
    stack: list[tuple[int, int, int]] = []  # (indent, abs_left, abs_top)
    buttons: list[tuple[int, int]] = []
    edits: list[tuple[int, int]] = []
    view_pat = re.compile(r"^(\s*)([A-Za-z0-9_.$]+)\{[^}]*\s(-?\d+),(-?\d+)-(-?\d+),(-?\d+)(?:\s+[^}]*)?\}(?:\[.*\])?$")

    for raw_ln in lines:
        ln = raw_ln.rstrip()
        if "View Hierarchy:" in ln:
            in_vh = True
            stack.clear()
            buttons.clear()
            edits.clear()
            continue
        if not in_vh:
            continue
        if ln.strip().startswith("Looper ") or ln.strip().startswith("Local Activity"):
            if buttons or edits:
                break
            continue
        m = view_pat.match(ln)
        if not m:
            continue
        indent = len(m.group(1))
        cls = m.group(2)
        l, t, r, b = int(m.group(3)), int(m.group(4)), int(m.group(5)), int(m.group(6))
        while stack and stack[-1][0] >= indent:
            stack.pop()
        px, py = (stack[-1][1], stack[-1][2]) if stack else (0, 0)
        abs_l, abs_t = px + l, py + t
        abs_r, abs_b = px + r, py + b
        stack.append((indent, abs_l, abs_t))
        if (abs_r - abs_l) > 8 and (abs_b - abs_t) > 8:
            center = ((abs_l + abs_r) // 2, (abs_t + abs_b) // 2)
            if cls.endswith("Button"):
                buttons.append(center)
            elif cls.endswith("EditText"):
                edits.append(center)

    out: dict[str, tuple[int, int]] = {}
    if pkg_name.startswith("org.wsa.bench.") and len(buttons) >= 1:
        out["btn_run_cpu_suite"] = buttons[0]
    elif pkg_name == "org.wsa.arm64.showcase" and len(buttons) >= 4 and len(edits) >= 1:
        out["btn_arm64_neon"] = buttons[0]
        out["btn_arm64_binfmt"] = buttons[1]
        out["btn_arm64_vulkan"] = buttons[2]
        out["btn_arm64_apply_seed"] = buttons[3]
        out["edit_arm64_seed"] = edits[0]
    return out


def run_host_benchmarks(bench_exe: Path) -> dict:
    print("[G4] Running Host Native Windows x64 benchmarks (wsa-bench-host.exe)...", flush=True)

    # Cold & warm startup
    t0 = time.perf_counter()
    st_cold_out = subprocess.check_output([str(bench_exe), "--startup-only"], stdin=subprocess.DEVNULL, text=True, timeout=30.0)
    cold_proc_ms = (time.perf_counter() - t0) * 1000.0
    st_json = json.loads(st_cold_out.split("WSA_BENCH_STARTUP_JSON=", 1)[1].splitlines()[0])

    t1 = time.perf_counter()
    subprocess.check_output([str(bench_exe), "--startup-only"], stdin=subprocess.DEVNULL, text=True, timeout=30.0)
    warm_proc_ms = (time.perf_counter() - t1) * 1000.0

    # 5-kernel CPU suite
    cpu_out = subprocess.check_output(
        [str(bench_exe), "--mode", "cpu", "--samples", "5"], stdin=subprocess.DEVNULL, text=True, timeout=120.0
    )
    cpu_json = json.loads(cpu_out.split("WSA_BENCH_CPU_JSON=", 1)[1].splitlines()[0])

    # 60 Hz & 120 Hz D3D11 3D benchmark (1280x720)
    gpu60_out = subprocess.check_output(
        [str(bench_exe), "--mode", "gpu", "--hz", "60", "--seconds", "4.0", "--width", "1280", "--height", "720"],
        stdin=subprocess.DEVNULL,
        text=True,
        timeout=60.0,
    )
    gpu60_json = json.loads(gpu60_out.split("WSA_BENCH_GPU_JSON=", 1)[1].splitlines()[0])

    gpu120_out = subprocess.check_output(
        [str(bench_exe), "--mode", "gpu", "--hz", "120", "--seconds", "4.0", "--width", "1280", "--height", "720"],
        stdin=subprocess.DEVNULL,
        text=True,
        timeout=60.0,
    )
    gpu120_json = json.loads(gpu120_out.split("WSA_BENCH_GPU_JSON=", 1)[1].splitlines()[0])

    return {
        "startup": {
            "cold_process_ms": round(cold_proc_ms, 2),
            "warm_process_ms": round(warm_proc_ms, 2),
            "cold_d3d11_first_frame_ms": round(gpu60_json["first_frame_ms"], 2),
            "warm_d3d11_first_frame_ms": round(gpu120_json["first_frame_ms"], 2),
            "working_set_cpu_mb": round(cpu_json["working_set_mb"], 2),
            "working_set_gpu_mb": round(gpu60_json["working_set_mb"], 2),
        },
        "cpu": cpu_json,
        "gpu_60hz": gpu60_json,
        "gpu_120hz": gpu120_json,
    }


def run_guest_app_benchmark(
    *,
    label: str,
    pkg_name: str,
    expected_arch: str,
    expect_native_bridge: bool,
    ctl_exe: Path,
    daemon_pipe: str,
    ui_pipe: str,
    console: g2.GuestConsoleDriver,
    crosvm_pid: int,
    log_dir: Path,
) -> dict:
    print(f"[G4] Running WSA guest benchmark for {label} ({pkg_name})...", flush=True)
    logical_cpus = max(1, os.cpu_count() or 1)

    console.run_sh(f"su 0 am force-stop {pkg_name}")
    wait_wh_deadline = time.perf_counter() + 8.0
    while find_process_pids_by_name("wsa-window-host.exe"):
        if time.perf_counter() >= wait_wh_deadline:
            raise TimeoutError(f"{label}: previous wsa-window-host.exe did not exit within 8s")
        time.sleep(0.15)
    time.sleep(0.4)
    console.run_sh("su 0 logcat -c")
    st_before = g2.call_ctl(ctl_exe, daemon_pipe, "status")
    ws_before_mb = float(st_before.get("crosvmWorkingSetMb", 0.0))

    # 1. Cold Launch @ 60 Hz (cold Android process + cold WinUI 3 host -> first zero-copy GPU frame)
    t_cold = time.perf_counter()
    open60 = g2.call_ctl(
        ctl_exe,
        daemon_pipe,
        "launch",
        pkg_name,
        "--width",
        "1280",
        "--height",
        "720",
        "--density",
        "240",
        "--fps",
        "60",
        "--wait-frame",
        timeout=60.0,
    )
    cold_launch_ms = (time.perf_counter() - t_cold) * 1000.0
    win60_id = int(open60["windowId"])
    time.sleep(0.8)

    shot_path = log_dir / f"g4-bench-{expected_arch}-3d.png"
    g2.call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win60_id), str(shot_path))
    shot_stats = count_non_black_and_colorful_pixels(shot_path)
    if shot_stats["non_black_ratio"] < 0.90 or shot_stats["colorful_3d_ratio"] < 0.08:
        raise RuntimeError(f"{label} 3D zero-copy screenshot failed visual check: {shot_stats}")

    # Sample 4.0s steady 60 Hz zero-copy 3D pipeline
    win_host_pids = find_process_pids_by_name("wsa-window-host.exe")
    tracked_pids = [crosvm_pid, *win_host_pids]
    call_ui_pipe(ui_pipe, {"cmd": "bench_begin", "windowId": win60_id})
    cpu_t0 = get_pids_cpu_100ns(tracked_pids)
    wall_t0 = time.perf_counter()
    time.sleep(4.0)
    wall_dt60 = time.perf_counter() - wall_t0
    cpu_dt60 = (get_pids_cpu_100ns(tracked_pids) - cpu_t0) * 1e-7
    zc60 = call_ui_pipe(ui_pipe, {"cmd": "bench_collect", "windowId": win60_id, "durationSec": wall_dt60})
    host_cpu_60 = (cpu_dt60 / (wall_dt60 * logical_cpus)) * 100.0
    if int(zc60.get("cpuCopyBytes", -1)) != 0 or not zc60.get("luidMatched"):
        raise RuntimeError(f"{label} 60 Hz zero-copy invariant violated: {zc60}")

    # Keep wsa-window-host resident via native WinUI 3 Launcher (0 virtio-gpu scanout contention)
    # while closing win60_id so Warm Launch measures true warm Android app re-open on the resident host!
    g2.call_ctl(ctl_exe, daemon_pipe, "launcher")
    time.sleep(0.25)
    g2.call_ctl(ctl_exe, daemon_pipe, "close", str(win60_id))
    time.sleep(0.8)

    # 2. Warm Launch @ 120 Hz (1280x720, 240 dpi)
    t_warm = time.perf_counter()
    open120 = g2.call_ctl(
        ctl_exe,
        daemon_pipe,
        "launch",
        pkg_name,
        "--width",
        "1280",
        "--height",
        "720",
        "--density",
        "240",
        "--fps",
        "120",
        "--wait-frame",
        timeout=60.0,
    )
    warm_launch_ms = (time.perf_counter() - t_warm) * 1000.0
    win120_id = int(open120["windowId"])
    # Close background Launcher via Named Pipe RPC (100% lock-screen safe) so only win120_id renders
    call_ui_pipe(ui_pipe, {"cmd": "close_launcher"})
    time.sleep(0.5)

    win_host_pids = find_process_pids_by_name("wsa-window-host.exe")
    tracked_pids = [crosvm_pid, *win_host_pids]
    call_ui_pipe(ui_pipe, {"cmd": "bench_begin", "windowId": win120_id})
    cpu_t1 = get_pids_cpu_100ns(tracked_pids)
    wall_t1 = time.perf_counter()
    time.sleep(4.0)
    wall_dt120 = time.perf_counter() - wall_t1
    cpu_dt120 = (get_pids_cpu_100ns(tracked_pids) - cpu_t1) * 1e-7
    zc120 = call_ui_pipe(ui_pipe, {"cmd": "bench_collect", "windowId": win120_id, "durationSec": wall_dt120})
    host_cpu_120 = (cpu_dt120 / (wall_dt120 * logical_cpus)) * 100.0
    if int(zc120.get("cpuCopyBytes", -1)) != 0 or not zc120.get("luidMatched"):
        raise RuntimeError(f"{label} 120 Hz zero-copy invariant violated: {zc120}")

    # 3. Trigger 5-Kernel CPU + Vulkan Ranchu Benchmark by tapping the UI button via wsa-ctl!
    ui_ctrls = dump_activity_controls(console, pkg_name)
    if "btn_run_cpu_suite" not in ui_ctrls:
        raise RuntimeError(f"{label}: missing btn_run_cpu_suite in dumpsys activity View Hierarchy: {ui_ctrls}")
    bx, by = ui_ctrls["btn_run_cpu_suite"]
    g2.call_ctl(ctl_exe, daemon_pipe, "tap", str(win120_id), str(bx), str(by))

    cpu_result = None
    vk_result = None
    abi_info = None
    gl_info = None
    deadline = time.perf_counter() + 90.0
    while time.perf_counter() < deadline:
        logs = console.run_sh("su 0 logcat -d -s WsaBench:I")
        for ln in logs.splitlines():
            if f"WSA_BENCH_READY pkg={pkg_name} abi=" in ln and abi_info is None:
                abi_info = json.loads(ln.split("abi=", 1)[1].strip())
            if f"WSA_BENCH_GL_READY pkg={pkg_name} json=" in ln and gl_info is None:
                gl_info = json.loads(ln.split("json=", 1)[1].strip())
            if f"WSA_BENCH_VULKAN_RESULT pkg={pkg_name} json=" in ln:
                vk_result = json.loads(ln.split("json=", 1)[1].strip())
            if f"WSA_BENCH_CPU_RESULT pkg={pkg_name} json=" in ln:
                cpu_result = json.loads(ln.split("json=", 1)[1].strip())
        if cpu_result is not None and vk_result is not None:
            break
        time.sleep(0.5)

    if cpu_result is None or vk_result is None or abi_info is None or gl_info is None:
        raise RuntimeError(
            f"Timed out waiting for {label} CPU/Vulkan benchmark logs "
            f"(abi={abi_info}, gl={gl_info}, vk={vk_result}, cpu={cpu_result})"
        )

    if abi_info.get("arch") != expected_arch or bool(abi_info.get("native_bridge_loaded")) != expect_native_bridge:
        raise RuntimeError(f"{label} ABI / NativeBridge mismatch: {abi_info}")
    if not vk_result.get("ok") or not vk_result.get("ahb_props_ok"):
        raise RuntimeError(f"{label} Vulkan Ranchu + AHardwareBuffer check failed: {vk_result}")
    if "swiftshader" in str(gl_info.get("renderer", "")).lower():
        raise RuntimeError(f"{label} fell back to SwiftShader instead of hardware GPU: {gl_info}")

    st_after = g2.call_ctl(ctl_exe, daemon_pipe, "status")
    ws_after_mb = float(st_after.get("crosvmWorkingSetMb", 0.0))

    shot_done = log_dir / f"g4-bench-{expected_arch}-done.png"
    g2.call_ctl(ctl_exe, daemon_pipe, "screenshot", str(win120_id), str(shot_done))
    g2.call_ctl(ctl_exe, daemon_pipe, "close", str(win120_id))
    time.sleep(0.5)

    return {
        "package": pkg_name,
        "abi_info": abi_info,
        "gl_info": gl_info,
        "vulkan": vk_result,
        "screenshot": shot_stats,
        "startup_memory": {
            "cold_launch_ms": round(cold_launch_ms, 2),
            "warm_launch_ms": round(warm_launch_ms, 2),
            "guest_rss_before_mb": round(float(cpu_result["rss_before_mb"]), 2),
            "guest_rss_after_mb": round(float(cpu_result["rss_after_mb"]), 2),
            "crosvm_ws_before_mb": round(ws_before_mb, 2),
            "crosvm_ws_after_mb": round(ws_after_mb, 2),
            "crosvm_ws_delta_mb": round(max(0.0, ws_after_mb - ws_before_mb), 2),
        },
        "cpu": cpu_result,
        "gpu_60hz": {
            "fps": round(float(zc60["fps"]), 3),
            "handoff_p50_ms": round(float(zc60["p50Ms"]), 3),
            "handoff_p95_ms": round(float(zc60["p95Ms"]), 3),
            "host_cpu_pct": round(host_cpu_60, 3),
            "vram_mb": round(float(zc60["vramMb"]), 2),
            "cpu_copy_bytes": int(zc60["cpuCopyBytes"]),
        },
        "gpu_120hz": {
            "fps": round(float(zc120["fps"]), 3),
            "handoff_p50_ms": round(float(zc120["p50Ms"]), 3),
            "handoff_p95_ms": round(float(zc120["p95Ms"]), 3),
            "host_cpu_pct": round(host_cpu_120, 3),
            "vram_mb": round(float(zc120["vramMb"]), 2),
            "cpu_copy_bytes": int(zc120["cpuCopyBytes"]),
        },
    }


def build_markdown_benchmark_report(host: dict, wsa_x86: dict, wsa_arm64: dict) -> str:
    hk = host["cpu"]["suite"]["kernels"]
    xk = wsa_x86["cpu"]["suite"]["kernels"]
    ak = wsa_arm64["cpu"]["suite"]["kernels"]

    lines = [
        "# WHP G4 三方同源性能基准报告（Host Windows x64 vs WSA x86_64 vs WSA + arm64-v8a 转译）",
        "",
        f"- **GPU / 零拷贝适配器**：`{host['gpu_60hz']['adapter']}`（`luidMatched=true`，`cpuCopyBytes=0`）",
        f"- **来宾 Android ABI / NativeBridge**：`x86_64,arm64-v8a` / `libndk_translation.so`",
        f"- **来宾 GLES / Vulkan 渲染后端**：`{wsa_arm64['gl_info']['renderer']}` / `{wsa_arm64['vulkan']['device_name']}`",
        "",
        "## 1. CPU 同源五项基准（吞吐、转译效率百分比与 JIT 首次预热耗时）",
        "",
        "| 子项 | 单位 | Host Windows x64 | WSA 原生 `x86_64` (vs Host) | WSA `arm64-v8a` 转译 (vs WSA `x86_64` / vs Host) | ARM64 首次预热 `cold_ms` vs 稳态 `warm_ms` | 跨架构校验和 |",
        "|---|---|---:|---:|---:|---:|---|",
    ]
    labels = [
        ("int_branch", "标量整型与多路分支"),
        ("fp32_gemm_256", "FP32 256×256 矩阵乘"),
        ("fp64_gemm_192", "FP64 192×192 矩阵乘"),
        ("simd_f32x4", "128-bit SIMD (SSE2 ↔ NEON)"),
        ("lz_sha256", "LZ 压缩解压 + SHA-256"),
    ]
    for key, title in labels:
        ht = hk[key]["throughput"]
        xt = xk[key]["throughput"]
        at = ak[key]["throughput"]
        x_vs_h = (xt / ht * 100.0) if ht > 0 else 0.0
        a_vs_x = (at / xt * 100.0) if xt > 0 else 0.0
        a_vs_h = (at / ht * 100.0) if ht > 0 else 0.0
        cs_match = "一致" if (hk[key]["checksum"] == xk[key]["checksum"] == ak[key]["checksum"]) else "近似一致"
        lines.append(
            f"| {title} (`{key}`) | {hk[key]['unit']} | **{ht:.2f}** | **{xt:.2f}** ({x_vs_h:.1f}%) | "
            f"**{at:.2f}** ({a_vs_x:.1f}% / {a_vs_h:.1f}%) | `{ak[key]['cold_first_ms']:.2f} ms` → `{ak[key]['warm_median_ms']:.2f} ms` | "
            f"`{ak[key]['checksum']}` ({cs_match}) |"
        )

    fp32_arm_vs_wsa = (
        (ak["fp32_gemm_256"]["throughput"] / xk["fp32_gemm_256"]["throughput"] * 100.0)
        if xk["fp32_gemm_256"]["throughput"] > 0
        else 0.0
    )
    simd_arm_vs_wsa = (
        (ak["simd_f32x4"]["throughput"] / xk["simd_f32x4"]["throughput"] * 100.0)
        if xk["simd_f32x4"]["throughput"] > 0
        else 0.0
    )
    lines.extend(
        [
            "",
            f"> 注：三端均基于同一份 `wsa_bench_core.h` C++17 核心并以 Clang `-O3` 编译（Host Windows x64 `clang-cl /clang:-O3` SSE4.2、WSA `x86_64` Clang `-O3` SSE4.2、WSA `arm64-v8a` Clang `-O3` ARMv8-A NEON）；`fp32_gemm_256` 与 `simd_f32x4` 在 `libndk_translation` 转译下分别达到原生 WSA `x86_64` 的 **{fp32_arm_vs_wsa:.1f}%** 与 **{simd_arm_vs_wsa:.1f}%**，五项跨架构校验和均 100% 严格一致。",
            "",
            "## 2. 3D 图形渲染与跨进程 GPU 零拷贝链路对比（同 27 立方体 8 谐波着色场景，`1280×720`）",
            "",
            "| 档位与指标 | Host Windows x64 (原生 D3D11) | WSA 原生 `x86_64` (GLES3→ANGLE→Vulkan→零拷贝) | WSA `arm64-v8a` (ARM64→代理→Vulkan→零拷贝) |",
            "|---|---:|---:|---:|",
            f"| **60 Hz 呈现帧率 (FPS)** | {host['gpu_60hz']['fps']:.2f} | {wsa_x86['gpu_60hz']['fps']:.2f} | {wsa_arm64['gpu_60hz']['fps']:.2f} |",
            f"| **60 Hz GPU 交接延迟 P50 / P95 (ms)** | {host['gpu_60hz']['gpu_latency_p50_ms']:.3f} / {host['gpu_60hz']['gpu_latency_p95_ms']:.3f} | {wsa_x86['gpu_60hz']['handoff_p50_ms']:.3f} / {wsa_x86['gpu_60hz']['handoff_p95_ms']:.3f} | {wsa_arm64['gpu_60hz']['handoff_p50_ms']:.3f} / {wsa_arm64['gpu_60hz']['handoff_p95_ms']:.3f} |",
            f"| **60 Hz 宿主 CPU 占用 (%)** | {host['gpu_60hz']['host_cpu_pct']:.2f}% | {wsa_x86['gpu_60hz']['host_cpu_pct']:.2f}% | {wsa_arm64['gpu_60hz']['host_cpu_pct']:.2f}% |",
            f"| **60 Hz 宿主本地显存 (VRAM MB)** | {host['gpu_60hz']['vram_mb']:.2f} MB | {wsa_x86['gpu_60hz']['vram_mb']:.2f} MB | {wsa_arm64['gpu_60hz']['vram_mb']:.2f} MB |",
            f"| **120 Hz 呈现帧率 (FPS)** | {host['gpu_120hz']['fps']:.2f} | {wsa_x86['gpu_120hz']['fps']:.2f} | {wsa_arm64['gpu_120hz']['fps']:.2f} |",
            f"| **120 Hz GPU 交接延迟 P50 / P95 (ms)** | {host['gpu_120hz']['gpu_latency_p50_ms']:.3f} / {host['gpu_120hz']['gpu_latency_p95_ms']:.3f} | {wsa_x86['gpu_120hz']['handoff_p50_ms']:.3f} / {wsa_x86['gpu_120hz']['handoff_p95_ms']:.3f} | {wsa_arm64['gpu_120hz']['handoff_p50_ms']:.3f} / {wsa_arm64['gpu_120hz']['handoff_p95_ms']:.3f} |",
            f"| **120 Hz 宿主 CPU 占用 (%)** | {host['gpu_120hz']['host_cpu_pct']:.2f}% | {wsa_x86['gpu_120hz']['host_cpu_pct']:.2f}% | {wsa_arm64['gpu_120hz']['host_cpu_pct']:.2f}% |",
            f"| **120 Hz 宿主本地显存 (VRAM MB)** | {host['gpu_120hz']['vram_mb']:.2f} MB | {wsa_x86['gpu_120hz']['vram_mb']:.2f} MB | {wsa_arm64['gpu_120hz']['vram_mb']:.2f} MB |",
            "",
            "## 3. 启动耗时与内存开销对比",
            "",
            "| 指标 | Host Windows x64 | WSA 原生 `x86_64` | WSA `arm64-v8a` 转译 |",
            "|---|---:|---:|---:|",
            f"| **冷启动首帧耗时 (ms)** | {host['startup']['cold_d3d11_first_frame_ms']:.2f} ms | {wsa_x86['startup_memory']['cold_launch_ms']:.2f} ms | {wsa_arm64['startup_memory']['cold_launch_ms']:.2f} ms |",
            f"| **热启动首帧耗时 (ms)** | {host['startup']['warm_d3d11_first_frame_ms']:.2f} ms | {wsa_x86['startup_memory']['warm_launch_ms']:.2f} ms | {wsa_arm64['startup_memory']['warm_launch_ms']:.2f} ms |",
            f"| **进程 RSS / Working Set (MB)** | {host['startup']['working_set_gpu_mb']:.2f} MB | {wsa_x86['startup_memory']['guest_rss_after_mb']:.2f} MB | {wsa_arm64['startup_memory']['guest_rss_after_mb']:.2f} MB |",
            f"| **宿主 `crosvm` Working Set 增量 (MB)** | N/A | +{wsa_x86['startup_memory']['crosvm_ws_delta_mb']:.2f} MB | +{wsa_arm64['startup_memory']['crosvm_ws_delta_mb']:.2f} MB |",
            "",
        ]
    )
    return "\n".join(lines)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--runtime-dir", required=True)
    ap.add_argument("--image-dir", required=True)
    ap.add_argument("--log-dir", required=True)
    ap.add_argument("--daemon-exe", required=True)
    ap.add_argument("--ctl-exe", required=True)
    ap.add_argument("--window-host-exe", required=True)
    ap.add_argument("--bench-host-exe", required=True)
    args = ap.parse_args()

    runtime_dir = Path(args.runtime_dir).resolve()
    image_dir = Path(args.image_dir).resolve()
    log_dir = Path(args.log_dir).resolve()
    daemon_exe = Path(args.daemon_exe).resolve()
    ctl_exe = Path(args.ctl_exe).resolve()
    win_host_exe = Path(args.window_host_exe).resolve()
    bench_host_exe = Path(args.bench_host_exe).resolve()

    g2.verify_medium_integrity_and_zero_adb()

    mf_hits = g2.check_pe_no_mf_codecs(
        [
            runtime_dir / "crosvm.exe",
            runtime_dir / "gfxstream_backend.dll",
            daemon_exe,
            ctl_exe,
            win_host_exe,
            bench_host_exe,
        ]
    )
    if mf_hits != 0:
        raise SystemExit(f"Forbidden Media Foundation codec imports detected: {mf_hits}")

    # 1. Static APK ELF64 & ABI Purity Audit
    apk_x86 = image_dir / "apks" / "WsaBenchX86_64.apk"
    apk_arm64 = image_dir / "apks" / "WsaBenchArm64.apk"
    apk_showcase = image_dir / "apks" / "WsaArm64Showcase.apk"
    apk_audits = {
        "bench_x86_64": audit_apk_elf_abis(apk_x86, "x86_64", EM_X86_64, ["libwsa_bench_jni.so"]),
        "bench_arm64": audit_apk_elf_abis(apk_arm64, "arm64-v8a", EM_AARCH64, ["libwsa_bench_jni.so"]),
        "showcase_arm64": audit_apk_elf_abis(
            apk_showcase, "arm64-v8a", EM_AARCH64, ["libwsa_bench_jni.so", "libwsa_arm64_cli_exec.so"]
        ),
    }
    print("[G4] APK ELF64 ABI audits passed:", json.dumps(apk_audits), flush=True)

    manifest_txt = (image_dir / "manifest.txt").read_text(encoding="utf-8")
    if "arm64_translation=1" not in manifest_txt or "arm64_translator_sha256=none" in manifest_txt:
        raise SystemExit(
            f"Image in {image_dir} was not packaged with WSA_ENABLE_ARM64_TRANSLATION=1:\n{manifest_txt}"
        )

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

    # 2. Run Host Native Windows x64 Benchmarks first on idle host
    host_bench = run_host_benchmarks(bench_host_exe)

    g3.prepare_sparse_disks(image_dir, work_disks)
    daemon_pipe = rf"\\.\pipe\WsaDaemonG4_{uuid.uuid4().hex[:8]}"
    daemon_out = (log_dir / "wsa-daemon.stdout.log").open("w", encoding="utf-8")
    daemon_err = (log_dir / "wsa-daemon.stderr.log").open("w", encoding="utf-8")

    print(f"[G4] Starting wsa-daemon on {daemon_pipe}...", flush=True)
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
            "900",
            "--console-pipe",
            "--prevent-standby",
        ],
        stdin=subprocess.DEVNULL,
        stdout=daemon_out,
        stderr=daemon_err,
        cwd=str(daemon_exe.parent),
    )

    console = None
    summary: dict = {"pe_mf_codec_imports": mf_hits, "apk_elf_audits": apk_audits}
    try:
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
        crosvm_pid = int(status["crosvmPid"])
        ui_pipe = rf"\\.\pipe\{host_guid}\wsa-ui"
        summary["boot_seconds"] = round(boot_sec, 2)
        summary["protocol"] = f"1.{int(status.get('protocolMinor', 0))}"

        print(
            f"[G4] Daemon ready in {boot_sec:.2f}s (guestSupportedAbis={status.get('guestSupportedAbis')}, "
            f"guestNativeBridge={status.get('guestNativeBridge')})",
            flush=True,
        )
        if status.get("guestSupportedAbis") != "x86_64,arm64-v8a":
            raise RuntimeError(f"Expected guestSupportedAbis='x86_64,arm64-v8a', got {status}")
        if status.get("guestNativeBridge") != "libndk_translation.so":
            raise RuntimeError(f"Expected guestNativeBridge='libndk_translation.so', got {status}")

        console_pipe = rf"\\.\pipe\WsaDaemonConsole_{host_guid[:8]}"
        console = g2.GuestConsoleDriver(console_pipe, vm_logs / "console.log")
        console.connect(timeout=20.0)

        # Verify guest NativeBridge properties, partition ABI consistency (/system & /product), & GKI 6.18.32 binfmt_misc
        nb_prop = console.run_sh("su 0 getprop ro.dalvik.vm.native.bridge").strip()
        abilist_prop = console.run_sh("su 0 getprop ro.product.cpu.abilist").strip()
        sys_abilist_prop = console.run_sh("su 0 getprop ro.system.product.cpu.abilist").strip()
        prod_abilist_prop = console.run_sh("su 0 getprop ro.product.product.cpu.abilist").strip()
        exec_prop = console.run_sh("su 0 getprop ro.enable.native.bridge.exec").strip()
        bm_dyn = console.run_sh("su 0 cat /proc/sys/fs/binfmt_misc/arm64_dyn").strip()
        bm_exe = console.run_sh("su 0 cat /proc/sys/fs/binfmt_misc/arm64_exe").strip()
        if (
            nb_prop != "libndk_translation.so"
            or abilist_prop != "x86_64,arm64-v8a"
            or sys_abilist_prop != "x86_64,arm64-v8a"
            or prod_abilist_prop != "x86_64,arm64-v8a"
            or exec_prop != "1"
        ):
            raise RuntimeError(
                f"Unexpected/desynchronized guest NativeBridge props: nb={nb_prop} "
                f"abilist={abilist_prop} sys={sys_abilist_prop} prod={prod_abilist_prop} exec={exec_prop}"
            )
        if "enabled" not in bm_dyn or "ndk_translation_program_runner_binfmt_misc_arm64" not in bm_dyn:
            raise RuntimeError(f"arm64_dyn binfmt_misc not properly registered:\n{bm_dyn}")
        if "enabled" not in bm_exe or "ndk_translation_program_runner_binfmt_misc_arm64" not in bm_exe:
            raise RuntimeError(f"arm64_exe binfmt_misc not properly registered:\n{bm_exe}")
        summary["guest_native_bridge"] = {
            "ro_dalvik_vm_native_bridge": nb_prop,
            "ro_product_cpu_abilist": abilist_prop,
            "ro_system_product_cpu_abilist": sys_abilist_prop,
            "ro_product_product_cpu_abilist": prod_abilist_prop,
            "ro_enable_native_bridge_exec": exec_prop,
            "binfmt_misc_arm64_dyn_enabled": True,
            "binfmt_misc_arm64_exe_enabled": True,
        }

        # 3. Install WsaBenchX86_64.apk & Pure-ARM64 WsaBenchArm64.apk side-by-side (0 ADB)
        inst_x86 = g2.call_ctl(ctl_exe, daemon_pipe, "install", str(apk_x86), timeout=90.0)
        inst_arm = g2.call_ctl(ctl_exe, daemon_pipe, "install", str(apk_arm64), timeout=90.0)
        if inst_x86.get("packageName") != "org.wsa.bench.x86_64" or inst_arm.get("packageName") != "org.wsa.bench.arm64":
            raise RuntimeError(f"Unexpected benchmark APK install response: {inst_x86} / {inst_arm}")

        abi_x86_pkg = console.run_sh("su 0 dumpsys package org.wsa.bench.x86_64 | grep primaryCpuAbi").strip()
        abi_arm_pkg = console.run_sh("su 0 dumpsys package org.wsa.bench.arm64 | grep primaryCpuAbi").strip()
        if "primaryCpuAbi=x86_64" not in abi_x86_pkg or "primaryCpuAbi=arm64-v8a" not in abi_arm_pkg:
            raise RuntimeError(f"PackageManager primaryCpuAbi mismatch: x86={abi_x86_pkg!r}, arm64={abi_arm_pkg!r}")

        # 4. Run WSA Native x86_64 & WSA Translated arm64-v8a Benchmarks
        wsa_x86_bench = run_guest_app_benchmark(
            label="WSA Native x86_64",
            pkg_name="org.wsa.bench.x86_64",
            expected_arch="x86_64",
            expect_native_bridge=False,
            ctl_exe=ctl_exe,
            daemon_pipe=daemon_pipe,
            ui_pipe=ui_pipe,
            console=console,
            crosvm_pid=crosvm_pid,
            log_dir=log_dir,
        )
        wsa_arm64_bench = run_guest_app_benchmark(
            label="WSA Translated arm64-v8a",
            pkg_name="org.wsa.bench.arm64",
            expected_arch="arm64-v8a",
            expect_native_bridge=True,
            ctl_exe=ctl_exe,
            daemon_pipe=daemon_pipe,
            ui_pipe=ui_pipe,
            console=console,
            crosvm_pid=crosvm_pid,
            log_dir=log_dir,
        )

        # Cross-ISA deterministic parity verification!
        h_suite = host_bench["cpu"]["suite"]
        x_suite = wsa_x86_bench["cpu"]["suite"]
        a_suite = wsa_arm64_bench["cpu"]["suite"]
        if not (h_suite["roundtrip_ok"] and x_suite["roundtrip_ok"] and a_suite["roundtrip_ok"]):
            raise RuntimeError("LZ compression/decompression roundtrip failed")
        if not (h_suite["sha256"] == x_suite["sha256"] == a_suite["sha256"]):
            raise RuntimeError(
                f"Cross-ISA SHA-256 mismatch: host={h_suite['sha256']} x86={x_suite['sha256']} arm64={a_suite['sha256']}"
            )
        for exact_k in ("int_branch", "fp32_gemm_256", "fp64_gemm_192", "simd_f32x4", "lz_sha256"):
            cs_set = {
                h_suite["kernels"][exact_k]["checksum"],
                x_suite["kernels"][exact_k]["checksum"],
                a_suite["kernels"][exact_k]["checksum"],
            }
            if len(cs_set) != 1:
                raise RuntimeError(f"Cross-ISA checksum mismatch on {exact_k}: {cs_set}")
            for plat_label, plat_suite in (("host_win_x64", h_suite), ("wsa_x86_64", x_suite), ("wsa_arm64_v8a", a_suite)):
                cold_ms = float(plat_suite["kernels"][exact_k]["cold_first_ms"])
                warm_ms = float(plat_suite["kernels"][exact_k]["warm_median_ms"])
                if cold_ms <= 0.05 or warm_ms <= 0.05:
                    raise RuntimeError(
                        f"Suspicious zero/DCE timing on {plat_label}.{exact_k}: cold_ms={cold_ms}, warm_ms={warm_ms}"
                    )

        # 5. Interactive Representative Pure-ARM64 App (WsaArm64Showcase.apk) Real-User Simulation
        print("[G4] Testing representative pure-ARM64 interactive app (WsaArm64Showcase.apk)...", flush=True)
        console.run_sh("su 0 logcat -c")
        inst_show = g2.call_ctl(ctl_exe, daemon_pipe, "install-apk", str(apk_showcase), "--no-launch", timeout=90.0)
        if inst_show.get("packageName") != "org.wsa.arm64.showcase":
            raise RuntimeError(f"WsaArm64Showcase install-apk failed: {inst_show}")
        lnk_path = Path(inst_show.get("shortcutPath", ""))
        ico_path = Path(inst_show.get("iconIcoPath", ""))
        if not lnk_path.is_file() or not ico_path.is_file():
            raise RuntimeError(f"Start Menu .lnk/.ico missing for pure-ARM64 app: {inst_show}")

        show_open = g2.call_ctl(
            ctl_exe,
            daemon_pipe,
            "launch",
            "org.wsa.arm64.showcase",
            "--width",
            "1280",
            "--height",
            "720",
            "--density",
            "240",
            "--fps",
            "60",
            "--wait-frame",
            timeout=60.0,
        )
        show_win_id = int(show_open["windowId"])
        show_disp_id = int(show_open["displayId"])
        time.sleep(1.0)

        s_ctrls = dump_activity_controls(console, "org.wsa.arm64.showcase")
        for req_desc in ("btn_arm64_neon", "btn_arm64_binfmt", "btn_arm64_vulkan", "edit_arm64_seed", "btn_arm64_apply_seed"):
            if req_desc not in s_ctrls:
                raise RuntimeError(f"Missing {req_desc} in WsaArm64Showcase View Hierarchy: {s_ctrls}")

        # Click NEON Physics, binfmt_misc Exec, and Vulkan Ranchu buttons
        for btn_desc in ("btn_arm64_neon", "btn_arm64_binfmt", "btn_arm64_vulkan"):
            cx, cy = s_ctrls[btn_desc]
            g2.call_ctl(ctl_exe, daemon_pipe, "tap", str(show_win_id), str(cx), str(cy))
            time.sleep(0.6)

        # Click EditText, commit mixed English + Chinese UTF-8 text via WsaImeService, click Apply Seed
        ex, ey = s_ctrls["edit_arm64_seed"]
        g2.call_ctl(ctl_exe, daemon_pipe, "tap", str(show_win_id), str(ex), str(ey))
        time.sleep(0.4)
        seed_text = "你好ARM64转译2026"
        g2.call_ctl(ctl_exe, daemon_pipe, "text", str(show_win_id), seed_text)
        time.sleep(0.4)
        ax, ay = s_ctrls["btn_arm64_apply_seed"]
        g2.call_ctl(ctl_exe, daemon_pipe, "tap", str(show_win_id), str(ax), str(ay))
        time.sleep(0.6)

        # Drag-orbit + Scroll zoom in 3D viewport + dynamic resize 1280x720 -> 1600x960
        g2.call_ctl(ctl_exe, daemon_pipe, "drag", str(show_win_id), "480", "360", "760", "440", "--steps", "8")
        time.sleep(0.3)
        g2.call_ctl(ctl_exe, daemon_pipe, "scroll", str(show_win_id), "640", "420", "2.0")
        time.sleep(0.4)
        rsz = g2.call_ctl(ctl_exe, daemon_pipe, "resize", str(show_win_id), "1600", "960", timeout=30.0)
        if int(rsz.get("width", 0)) != 1600 or int(rsz.get("height", 0)) != 960:
            raise RuntimeError(f"Dynamic resize of pure-ARM64 showcase window failed: {rsz}")
        time.sleep(0.8)

        show_shot = log_dir / "g4-arm64-showcase-1600x960.png"
        g2.call_ctl(ctl_exe, daemon_pipe, "screenshot", str(show_win_id), str(show_shot))
        show_px = count_non_black_and_colorful_pixels(show_shot)
        if show_px["width"] != 1600 or show_px["height"] != 960 or show_px["non_black_ratio"] < 0.90:
            raise RuntimeError(f"Pure-ARM64 showcase resized screenshot invalid: {show_px}")

        show_logs = console.run_sh("su 0 logcat -d -s WsaArm64Studio:I WsaBench:I")
        for must_token in (
            "WSA_ARM64_SHOWCASE_NEON",
            "WSA_ARM64_SHOWCASE_BINFMT rc=0 out=WSA_BINFMT_ARM64_EXEC_OK arch=arm64-v8a",
            "WSA_ARM64_SHOWCASE_VULKAN",
            f"WSA_ARM64_SHOWCASE_SEED text={seed_text}",
            "WSA_ARM64_ORBIT",
            "WSA_ARM64_ZOOM",
        ):
            if must_token not in show_logs:
                raise RuntimeError(f"Missing expected log token {must_token!r} in WsaArm64Studio logs:\n{show_logs}")

        summary["arm64_showcase"] = {
            "shortcut_created": True,
            "neon_physics_ok": True,
            "binfmt_misc_arm64_exec_rc0": True,
            "vulkan_ranchu_ahb_ok": True,
            "chinese_ime_seed_hash_ok": True,
            "wheel_zoom_and_resize_1600x960": show_px,
        }

        # Uninstall test cleanup of user ARM64 app
        uninst = g2.call_ctl(ctl_exe, daemon_pipe, "uninstall", "org.wsa.arm64.showcase", timeout=30.0)
        if not uninst.get("ok") or lnk_path.exists():
            raise RuntimeError(f"Uninstall cleanup of pure-ARM64 app failed: {uninst}")

        # 6. Security & Crash Audit
        crash_buf = console.run_sh("su 0 logcat -b crash -d || true").strip()
        if "FATAL EXCEPTION" in crash_buf or "signal 11" in crash_buf or "SIGSEGV" in crash_buf:
            raise RuntimeError(f"Guest native/Java crash detected during G4:\n{crash_buf}")
        enforcing = console.run_sh("su 0 getenforce").strip()
        avc_raw = console.run_sh(
            "su 0 dmesg | grep -i 'avc:  denied' | grep -iE 'ndk_translation|berberis|binfmt|arm64|bench|showcase|wsa_bridge' || true"
        ).strip()
        if enforcing != "Enforcing":
            raise RuntimeError(f"Expected SELinux Enforcing, got {enforcing}")
        if avc_raw:
            raise RuntimeError(f"SELinux AVC denials detected:\n{avc_raw}")

        summary["selinux"] = enforcing
        summary["avc_denials"] = 0
        summary["benchmarks"] = {
            "host_win_x64": host_bench,
            "wsa_x86_64": wsa_x86_bench,
            "wsa_arm64_v8a": wsa_arm64_bench,
        }

        report_md = build_markdown_benchmark_report(host_bench, wsa_x86_bench, wsa_arm64_bench)
        (log_dir / "g4-benchmark-report.md").write_text(report_md, encoding="utf-8")
        print("\n" + report_md + "\n", flush=True)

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
    for exe_name in ("adb.exe", "crosvm.exe", "wsa-daemon.exe", "wsa-window-host.exe", "wsa-bench-host.exe"):
        tl = subprocess.check_output(["tasklist.exe", "/FI", f"IMAGENAME eq {exe_name}"], text=True)
        cnt = sum(1 for ln in tl.splitlines() if ln.lower().startswith(exe_name.lower()))
        lingering[exe_name] = cnt
    summary["lingering_processes"] = lingering
    if any(v != 0 for v in lingering.values()):
        raise SystemExit(f"Lingering WSA/ADB processes after shutdown: {lingering}")

    summary["result"] = "PASS"
    (log_dir / "g4-summary.json").write_text(
        json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )
    print("WHP G4 ACCEPTANCE PASSED", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
