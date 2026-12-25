#!/usr/bin/env python3
import argparse
import os
import re
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Report required fuzzer modules excluded from the active Soong list."
    )
    parser.add_argument(
        "--aosp-root",
        type=Path,
        default=Path.home() / "aosp" / "src",
    )
    args = parser.parse_args()

    root = args.aosp_root.resolve(strict=True)
    bindings_path = (
        root / "system/sepolicy/build/soong/service_fuzzer_bindings.go"
    )
    active_path = root / "out/.module_paths/Android.bp.list"
    bindings = set(
        re.findall(r'"([^"\n]*fuzzer[^"\n]*)"', bindings_path.read_text())
    )
    active = set(active_path.read_text().splitlines())
    locations: dict[str, list[str]] = {}

    module_pattern = re.compile(r'name:\s*"([^"]+)"')
    for directory, child_dirs, files in os.walk(root):
        child_dirs[:] = [
            child
            for child in child_dirs
            if child not in (".git", ".repo", "out")
        ]
        if "Android.bp" not in files:
            continue
        path = Path(directory) / "Android.bp"
        relative = path.relative_to(root).as_posix()
        text = path.read_text(errors="ignore")
        for name in module_pattern.findall(text):
            if name in bindings:
                locations.setdefault(name, []).append(relative)

    pruned = []
    for name, paths in sorted(locations.items()):
        if not any(path in active for path in paths):
            pruned.append((name, paths))

    print(
        f"bindings={len(bindings)} found={len(locations)} "
        f"pruned={len(pruned)} missing={len(bindings - locations.keys())}"
    )
    for name, paths in pruned:
        print(f"{name}\t{','.join(paths)}")
    for name in sorted(bindings - locations.keys()):
        print(f"{name}\t<not-found>")
    return 1 if pruned or bindings - locations.keys() else 0


if __name__ == "__main__":
    raise SystemExit(main())
