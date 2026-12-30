#!/usr/bin/env python3
"""Apply reproducible WHP Windows host patches from runtime-patches/ to exported crosvm/gfxstream.

Applies standard unified `.patch` files via `git apply` (idempotently checking `--reverse --check`
before applying) and stages standalone zero-copy source files (`wsa_zerocopy_sink.{h,cpp}`).
"""

from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import subprocess
import sys


def apply_git_patch(target_dir: Path, patch_file: Path, label: str) -> None:
    if not patch_file.is_file():
        raise FileNotFoundError(f"Missing patch file: {patch_file}")
    if patch_file.stat().st_size == 0:
        print(f"SKIP  {label} (empty patch)")
        return

    # Check if already cleanly applied (reverse-check succeeds).
    rev = subprocess.run(
        ["git", "apply", "--reverse", "--check", "--ignore-whitespace", str(patch_file)],
        cwd=str(target_dir),
        capture_output=True,
        text=True,
    )
    if rev.returncode == 0:
        print(f"SKIP  {label} (already applied)")
        return

    chk = subprocess.run(
        ["git", "apply", "--check", "--ignore-whitespace", str(patch_file)],
        cwd=str(target_dir),
        capture_output=True,
        text=True,
    )
    if chk.returncode != 0:
        raise RuntimeError(
            f"Patch check failed for {label} ({patch_file}) in {target_dir}:\n"
            f"{chk.stderr.strip() or chk.stdout.strip()}"
        )

    res = subprocess.run(
        ["git", "apply", "--ignore-whitespace", str(patch_file)],
        cwd=str(target_dir),
        capture_output=True,
        text=True,
    )
    if res.returncode != 0:
        raise RuntimeError(
            f"Patch apply failed for {label} ({patch_file}) in {target_dir}:\n"
            f"{res.stderr.strip() or res.stdout.strip()}"
        )
    print(f"PATCH {label} ({patch_file.name})")


def copy_if_changed(src: Path, dst: Path, label: str) -> None:
    if not src.is_file():
        raise FileNotFoundError(f"Missing standalone source: {src}")
    data = src.read_bytes()
    if dst.is_file() and dst.read_bytes() == data:
        print(f"SKIP  {label} (up to date)")
        return
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)
    print(f"COPY  {label}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--src-root",
        required=True,
        help="Directory containing exported crosvm/ and gfxstream/",
    )
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parents[2]
    patches_root = repo_root / "runtime-patches"
    src_root = Path(args.src_root).resolve()
    gfx_root = src_root / "gfxstream"
    crosvm_root = src_root / "crosvm"

    if not (gfx_root / "CMakeLists.txt").is_file():
        raise SystemExit(f"Missing exported gfxstream in {gfx_root}")
    if not (crosvm_root / "Cargo.toml").is_file():
        raise SystemExit(f"Missing exported crosvm in {crosvm_root}")

    for patch_file in sorted((patches_root / "gfxstream").glob("*.patch")):
        apply_git_patch(gfx_root, patch_file, f"gfxstream/{patch_file.name}")

    for name in ("wsa_zerocopy_sink.h", "wsa_zerocopy_sink.cpp"):
        copy_if_changed(
            patches_root / "gfxstream" / name,
            gfx_root / "host" / "vulkan" / name,
            f"gfxstream/host/vulkan/{name}",
        )

    for patch_file in sorted((patches_root / "crosvm").glob("*.patch")):
        apply_git_patch(crosvm_root, patch_file, f"crosvm/{patch_file.name}")

    print("DONE  all WHP host patches applied cleanly.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
