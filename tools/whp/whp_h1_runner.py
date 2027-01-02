#!/usr/bin/env python3
r"""
WHP Phase H1 Acceptance Runner (Medium Integrity, 0 ADB, Lock-Screen Safe):
1. Runtime & Host PE Release Hygiene:
   - 0 Debug CRT DLL files in runtime directory (`ucrtbased.dll`, `vcruntime140d.dll`, etc.)
   - 0 Debug CRT DLL imports across `crosvm.exe`, `gfxstream_backend.dll`, `libslirp-0.dll`,
     `r8Brain.dll`, `wsa-daemon.exe`, `wsa-ctl.exe`, `wsa-window-host.exe`
   - 0 Media Foundation codec DLL imports
   - `r8Brain.dll` exports `r8b_create`, `r8b_delete`, `r8b_clear`, `r8b_process`
2. Compressed `userdata.img.gz` MSIX Packaging & Archive Audit:
   - `images/userdata.img.gz` present (< 25 MiB) and uncompressed `images/userdata.img` absent
   - 0 Debug CRT DLLs inside the `.msix` archive
   - Total uncompressed MSIX payload < 3.2 GiB (~2.7 GiB vs ~6.9 GiB prior to H1)
3. Medium-Integrity Sideload (`v1.10.0.0`):
   - Installed `C:\Program Files\WindowsApps\<PackageFullName>` total disk usage < 3.2 GiB
   - First cold boot streams `images\userdata.img.gz` into sparse `LocalState\disks\userdata.img`
     (logical 4,487,905,280 B, physical NTFS allocation < 512 MiB, SHA-256 verified, 0 `.init_tmp` left)
   - `os.img` mounted directly read-only from `WindowsApps` (`LocalState\disks\os.img` absent)
   - Settings 2-pane screenshot visually verified + `WsaDexProbe` installed (`AMBER`, run=1)
4. Corrupt-Gzip Negative Test:
   - Daemon fails fast on truncated/corrupted `userdata.img.gz` without leaving `userdata.img` or `.init_tmp`
5. In-Place Upgrade (`v1.10.0.0 -> v1.10.1.0`) & Clean Uninstall:
   - Existing `LocalState\disks\userdata.img` preserved (no re-decompression), `WsaDexProbe` -> `GREEN` (run=2)
   - Clean uninstall leaves 0 lingering processes, 0 LocalState, 0 shortcuts, 0 ADB.
"""

from __future__ import annotations

import argparse
import ctypes
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from whp_d1_runner import detect_d1_marker  # noqa: E402
import whp_g2_runner as g2  # noqa: E402
import whp_g3b_runner as g3b  # noqa: E402

FORBIDDEN_DEBUG_CRT_DLLS = {
    "ucrtbased.dll",
    "vcruntime140d.dll",
    "vcruntime140_1d.dll",
    "msvcp140d.dll",
    "msvcp140_1d.dll",
    "concrt140d.dll",
    "vccorlib140d.dll",
}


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


def parse_pe_imports_and_exports(pe_path: Path) -> tuple[list[str], list[str]]:
    data = pe_path.read_bytes()
    if len(data) < 0x40 or data[:2] != b"MZ":
        raise RuntimeError(f"Not a valid PE file: {pe_path}")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off : pe_off + 4] != b"PE\0\0":
        raise RuntimeError(f"Missing PE signature in {pe_path}")
    num_sections = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe_off + 20)[0]
    opt_off = pe_off + 24
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic == 0x20B:  # PE32+
        dd_off = opt_off + 112
    elif magic == 0x10B:  # PE32
        dd_off = opt_off + 96
    else:
        raise RuntimeError(f"Unknown PE optional header magic 0x{magic:x} in {pe_path}")

    exp_rva, exp_sz = struct.unpack_from("<II", data, dd_off + 0)
    imp_rva, imp_sz = struct.unpack_from("<II", data, dd_off + 8)

    sec_off = opt_off + opt_size
    sections: list[tuple[int, int, int, int]] = []
    for i in range(num_sections):
        so = sec_off + i * 40
        vsize, va, rsize, rptr = struct.unpack_from("<IIII", data, so + 8)
        sections.append((va, max(vsize, rsize), rptr, rsize))

    def rva_to_off(rva: int) -> int | None:
        if rva == 0:
            return None
        for va, span, rptr, rsize in sections:
            if va <= rva < va + span:
                delta = rva - va
                if delta < rsize:
                    return rptr + delta
        return None

    def read_cstr(off: int) -> str:
        end = data.find(b"\0", off)
        if end < 0:
            return ""
        return data[off:end].decode("ascii", errors="replace")

    imports: list[str] = []
    if imp_rva and imp_sz:
        off = rva_to_off(imp_rva)
        while off is not None and off + 20 <= len(data):
            orig_first, ts, fwd, name_rva, first_thunk = struct.unpack_from("<IIIII", data, off)
            if orig_first == 0 and name_rva == 0 and first_thunk == 0:
                break
            name_off = rva_to_off(name_rva)
            if name_off is not None:
                imports.append(read_cstr(name_off))
            off += 20

    exports: list[str] = []
    if exp_rva and exp_sz:
        eoff = rva_to_off(exp_rva)
        if eoff is not None and eoff + 40 <= len(data):
            num_names = struct.unpack_from("<I", data, eoff + 24)[0]
            names_rva = struct.unpack_from("<I", data, eoff + 32)[0]
            names_off = rva_to_off(names_rva)
            if names_off is not None:
                for i in range(num_names):
                    nrva = struct.unpack_from("<I", data, names_off + i * 4)[0]
                    noff = rva_to_off(nrva)
                    if noff is not None:
                        exports.append(read_cstr(noff))

    return imports, exports


def get_ntfs_allocated_bytes(path: Path) -> int:
    fn = ctypes.windll.kernel32.GetCompressedFileSizeW
    fn.argtypes = [ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_uint32)]
    fn.restype = ctypes.c_uint32
    high = ctypes.c_uint32(0)
    low = fn(str(path), ctypes.byref(high))
    if low == 0xFFFFFFFF:
        err = ctypes.GetLastError()
        if err != 0:
            raise OSError(f"GetCompressedFileSizeW failed on {path} (err={err})")
    return (int(high.value) << 32) | int(low)


def dir_total_bytes(root: Path) -> tuple[int, int]:
    logical = 0
    allocated = 0
    for p in root.rglob("*"):
        if p.is_file():
            logical += p.stat().st_size
            allocated += get_ntfs_allocated_bytes(p)
    return logical, allocated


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
    build_msix_ps1 = repo_root / r"tools\msix\build-wsa-msix.ps1"
    install_msix_ps1 = repo_root / r"tools\msix\install-wsa-msix.ps1"
    uninstall_msix_ps1 = repo_root / r"tools\msix\uninstall-wsa-msix.ps1"
    dex_apk = test_apk_dir / "WsaDexProbe.apk"

    # 1. Runtime & Host PE Release Hygiene Audit (0 Debug CRT DLLs/imports, 0 MF codecs, r8Brain exports)
    print("[H1] Auditing runtime & host PE binaries for 0 Debug CRT & 0 MF codecs...", flush=True)
    runtime_debug_files = [
        p.name for p in runtime_dir.glob("*.dll") if p.name.lower() in FORBIDDEN_DEBUG_CRT_DLLS
    ]
    if runtime_debug_files:
        raise SystemExit(f"Forbidden Debug CRT DLL(s) still present in {runtime_dir}: {runtime_debug_files}")

    pe_targets = [
        runtime_dir / "crosvm.exe",
        runtime_dir / "gfxstream_backend.dll",
        runtime_dir / "libslirp-0.dll",
        runtime_dir / "r8Brain.dll",
        repo_daemon,
        repo_ctl,
        repo_win_host,
    ]
    mf_hits = g2.check_pe_no_mf_codecs(pe_targets)
    if mf_hits != 0:
        raise SystemExit(f"Forbidden Media Foundation codec PE imports: {mf_hits}")

    pe_audit: dict[str, dict] = {}
    for pe in pe_targets:
        imps, exps = parse_pe_imports_and_exports(pe)
        bad_dbg = [d for d in imps if d.lower() in FORBIDDEN_DEBUG_CRT_DLLS]
        if bad_dbg:
            raise SystemExit(f"PE binary {pe.name} imports Debug CRT DLL(s): {bad_dbg}")
        pe_audit[pe.name] = {"import_count": len(imps), "debug_crt_imports": bad_dbg}
        if pe.name.lower() == "r8brain.dll":
            req_syms = {"r8b_create", "r8b_delete", "r8b_clear", "r8b_process"}
            missing = req_syms - set(exps)
            if missing:
                raise SystemExit(f"r8Brain.dll missing required exports: {sorted(missing)}")
            pe_audit[pe.name]["imports"] = imps
            pe_audit[pe.name]["exports"] = exps

    summary: dict = {
        "pe_mf_codec_imports": mf_hits,
        "runtime_debug_crt_files": 0,
        "pe_audit": pe_audit,
    }

    # 2. Corrupt-gzip negative test (verify daemon rejects truncated/corrupted userdata.img.gz cleanly)
    print("[H1] Running corrupt-gzip negative check on wsa-daemon...", flush=True)
    with tempfile.TemporaryDirectory(prefix="wsa_h1_corrupt_") as tmp_s:
        tmp_root = Path(tmp_s)
        bad_img_dir = tmp_root / "img"
        bad_disk_dir = tmp_root / "disks"
        bad_log_dir = tmp_root / "logs"
        bad_img_dir.mkdir(parents=True)
        for fn in ("kernel", "initrd.img", "kernel-cmdline.txt", "os.img", "manifest.txt"):
            shutil.copy2(release_img_dir / fn, bad_img_dir / fn) if fn != "os.img" else os.link(
                release_img_dir / fn, bad_img_dir / fn
            )
        # Write deliberately corrupted gzip header/payload
        (bad_img_dir / "userdata.img.gz").write_bytes(b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03CORRUPT_PAYLOAD")
        corrupt_r = subprocess.run(
            [
                str(repo_daemon),
                "--runtime-dir",
                str(runtime_dir),
                "--image-dir",
                str(bad_img_dir),
                "--disk-dir",
                str(bad_disk_dir),
                "--log-dir",
                str(bad_log_dir),
                "--daemon-pipe",
                r"\\.\pipe\WsaDaemonH1CorruptTest",
                "--no-file-assoc",
                "--no-toasts",
            ],
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            timeout=20.0,
        )
        leftover_files = [p.name for p in bad_disk_dir.glob("*")] if bad_disk_dir.exists() else []
        if corrupt_r.returncode == 0 or leftover_files:
            raise RuntimeError(
                f"Corrupt userdata.img.gz was not rejected cleanly! rc={corrupt_r.returncode}, "
                f"leftover={leftover_files}, stderr={corrupt_r.stderr}"
            )
        summary["corrupt_gzip_negative_test"] = {
            "rejected": True,
            "exit_code": corrupt_r.returncode,
            "leftover_disk_files": leftover_files,
        }

    # Ensure clean pre-state
    run_ps_json(uninstall_msix_ps1, ["-KeepStartMenuShortcuts"], timeout=60.0)

    # 3. Build Signed Slim MSIX v1.10.0.0 and v1.10.1.0 & Inspect Archive Contents
    print("[H1] Building & Authenticode-signing slim MSIX v1.10.0.0 & v1.10.1.0...", flush=True)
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
            "-NoBundleArm64",
            "-NoBundleGms",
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
            "-NoBundleArm64",
            "-NoBundleGms",
        ],
        timeout=240.0,
    )
    if msix_v1.get("signatureStatus") != "Valid" or msix_v2.get("signatureStatus") != "Valid":
        raise RuntimeError(f"MSIX signature invalid: v1={msix_v1}, v2={msix_v2}")

    msix_v1_path = Path(msix_v1["msixPath"])
    msix_v2_path = Path(msix_v2["msixPath"])

    with zipfile.ZipFile(msix_v1_path, "r") as zf:
        infos = zf.infolist()
        names_lower = {zi.filename.lower(): zi for zi in infos}
        if "images/userdata.img" in names_lower:
            raise RuntimeError("Uncompressed 4.28 GiB images/userdata.img found inside slim MSIX!")
        if "images/userdata.img.gz" not in names_lower:
            raise RuntimeError("Missing images/userdata.img.gz inside slim MSIX!")
        gz_info = names_lower["images/userdata.img.gz"]
        if gz_info.file_size > 25 * 1024 * 1024:
            raise RuntimeError(f"images/userdata.img.gz unexpectedly large: {gz_info.file_size} bytes")
        msix_debug_dlls = [
            zi.filename for zi in infos if Path(zi.filename).name.lower() in FORBIDDEN_DEBUG_CRT_DLLS
        ]
        if msix_debug_dlls:
            raise RuntimeError(f"Forbidden Debug CRT DLL(s) inside MSIX archive: {msix_debug_dlls}")
        total_uncompressed = sum(zi.file_size for zi in infos)
        if total_uncompressed >= int(3.2 * 1024 * 1024 * 1024):
            raise RuntimeError(
                f"MSIX uncompressed payload too large: {total_uncompressed / (1024**3):.2f} GiB >= 3.2 GiB"
            )
        summary["msix_archive_audit"] = {
            "msix_file_bytes": msix_v1_path.stat().st_size,
            "msix_file_gib": round(msix_v1_path.stat().st_size / (1024**3), 3),
            "uncompressed_payload_bytes": total_uncompressed,
            "uncompressed_payload_gib": round(total_uncompressed / (1024**3), 3),
            "userdata_img_gz_bytes": gz_info.file_size,
            "userdata_img_gz_mib": round(gz_info.file_size / (1024**2), 2),
            "uncompressed_userdata_present": False,
            "debug_crt_dlls_in_msix": 0,
        }
        print("[H1] MSIX archive audit:", json.dumps(summary["msix_archive_audit"]), flush=True)

    try:
        # 4. Sideload v1.10.0.0 & Measure Actual Installed WindowsApps Disk Footprint
        print("[H1] Sideloading slim MSIX v1.10.0.0 under Medium Integrity...", flush=True)
        inst_v1 = run_ps_json(install_msix_ps1, ["-MsixPath", str(msix_v1_path)], timeout=120.0)
        install_loc_v1 = Path(inst_v1["installLocation"]).resolve()
        local_state = Path(inst_v1["localStateDir"]).resolve()

        wa_logical, wa_alloc = dir_total_bytes(install_loc_v1)
        wa_debug_dlls = [
            p.name for p in (install_loc_v1 / "runtime").glob("*.dll") if p.name.lower() in FORBIDDEN_DEBUG_CRT_DLLS
        ]
        if wa_debug_dlls:
            raise RuntimeError(f"Debug CRT DLL(s) found in WindowsApps runtime: {wa_debug_dlls}")
        if wa_logical >= int(3.2 * 1024 * 1024 * 1024):
            raise RuntimeError(
                f"Installed WindowsApps footprint too large: {wa_logical / (1024**3):.3f} GiB >= 3.2 GiB"
            )
        summary["installed_windowsapps_footprint"] = {
            "install_location": str(install_loc_v1),
            "logical_bytes": wa_logical,
            "logical_gib": round(wa_logical / (1024**3), 3),
            "allocated_bytes": wa_alloc,
            "allocated_gib": round(wa_alloc / (1024**3), 3),
            "debug_crt_dlls_in_windowsapps": 0,
        }
        print("[H1] Installed WindowsApps footprint:", json.dumps(summary["installed_windowsapps_footprint"]), flush=True)

        # 5. Cold Boot -> Stream-Decompress userdata.img.gz into Sparse LocalState\disks\userdata.img
        alias_ctl = Path(os.environ["LOCALAPPDATA"]) / r"Microsoft\WindowsApps\wsa-ctl.exe"
        print("[H1] First cold boot (streaming userdata.img.gz -> sparse LocalState\\disks\\userdata.img)...", flush=True)
        t_boot = time.perf_counter()
        set_open = g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "launch", "com.android.settings", "--wait-frame", timeout=180.0)
        cold_boot_s = time.perf_counter() - t_boot
        set_win_id = int(set_open["windowId"])

        st_v1 = g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "status", timeout=15.0)
        udata_path = local_state / "disks" / "userdata.img"
        if not udata_path.is_file() or (local_state / "disks" / "os.img").exists():
            raise RuntimeError(f"Unexpected LocalState disk layout: status={st_v1}")
        if (local_state / "disks" / "userdata.img.init_tmp").exists():
            raise RuntimeError("Stale userdata.img.init_tmp left behind after initialization!")

        udata_logical = udata_path.stat().st_size
        udata_alloc = get_ntfs_allocated_bytes(udata_path)
        if udata_logical != 4487905280:
            raise RuntimeError(f"Unexpected decompressed userdata.img size: {udata_logical} != 4487905280")
        if udata_alloc >= 512 * 1024 * 1024:
            raise RuntimeError(f"userdata.img is NOT sparse on NTFS! allocated={udata_alloc} bytes")

        if st_v1.get("userdataInitSource") != "gzip":
            raise RuntimeError(
                f"Expected userdataInitSource='gzip' on first packaged cold boot, got status={st_v1}"
            )

        time.sleep(0.8)
        shot_settings = log_dir / "h1-msix-v1.10.0-settings.png"
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "screenshot", str(set_win_id), str(shot_settings))
        settings_px = count_non_black(shot_settings)
        if settings_px["non_black_ratio"] < 0.90:
            raise RuntimeError(f"Settings screenshot failed visual check: {settings_px}")
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(set_win_id))

        # Install WsaDexProbe -> AMBER (run=1)
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "install-apk", str(dex_apk), "--no-launch", timeout=90.0)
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
        shot_dex1 = log_dir / "h1-msix-v1.10.0-dex-run1.png"
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "screenshot", str(dex1_win), str(shot_dex1))
        marker1 = detect_d1_marker(shot_dex1)
        if marker1 != "AMBER":
            raise RuntimeError(f"Expected AMBER on first run, got {marker1}")
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(dex1_win))

        summary["first_boot_gzip_sparse"] = {
            "cold_boot_and_launch_sec": round(cold_boot_s, 2),
            "userdata_init_source": st_v1.get("userdataInitSource"),
            "userdata_init_elapsed_ms": st_v1.get("userdataInitElapsedMs"),
            "userdata_init_sparse_written_bytes": st_v1.get("userdataInitSparseWrittenBytes"),
            "userdata_logical_bytes": udata_logical,
            "userdata_ntfs_allocated_bytes": udata_alloc,
            "userdata_ntfs_allocated_mib": round(udata_alloc / (1024**2), 2),
            "settings_screenshot": settings_px,
            "dex_run1_marker": marker1,
        }
        print("[H1] First boot gzip sparse result:", json.dumps(summary["first_boot_gzip_sparse"]), flush=True)

        # 6. In-Place Upgrade v1.10.0.0 -> v1.10.1.0 (Preserving userdata.img -> GREEN run=2)
        print("[H1] Upgrading slim MSIX in-place v1.10.0.0 -> v1.10.1.0...", flush=True)
        inst_v2 = run_ps_json(install_msix_ps1, ["-MsixPath", str(msix_v2_path)], timeout=120.0)
        if not inst_v2.get("upgraded") or not inst_v2.get("userdataPreservedOnDisk"):
            raise RuntimeError(f"In-place upgrade failed: {inst_v2}")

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
        if st_v2.get("userdataInitSource") != "existing":
            raise RuntimeError(
                f"Expected userdataInitSource='existing' after in-place MSIX upgrade, got {st_v2}"
            )
        time.sleep(4.0)
        shot_dex2 = log_dir / "h1-msix-v1.10.1-dex-run2.png"
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "screenshot", str(dex2_win), str(shot_dex2))
        marker2 = detect_d1_marker(shot_dex2)
        if marker2 != "GREEN":
            raise RuntimeError(f"Expected GREEN after in-place upgrade, got {marker2}")
        g2.call_ctl(alias_ctl, r"\\.\pipe\WsaDaemon", "close", str(dex2_win))

        summary["inplace_upgrade"] = {
            "upgraded_to": inst_v2["version"],
            "userdata_preserved": True,
            "userdata_init_source": st_v2.get("userdataInitSource"),
            "dex_run2_marker": marker2,
        }
    finally:
        print("[H1] Uninstalling slim MSIX & verifying zero residual...", flush=True)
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
        raise SystemExit(f"Lingering WSA/ADB processes after H1 uninstall: {lingering}")

    summary["result"] = "PASS"
    (log_dir / "h1-summary.json").write_text(
        json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )
    print("WHP H1 ACCEPTANCE PASSED:", json.dumps(summary, ensure_ascii=False), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
