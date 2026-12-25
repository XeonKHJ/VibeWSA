#!/usr/bin/env python3
import argparse
import json
from collections import defaultdict, deque
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Trace unresolved and disabled dependencies in Soong debug JSON."
    )
    parser.add_argument("debug_file", type=Path)
    parser.add_argument("module")
    parser.add_argument("--variant")
    args = parser.parse_args()

    data = json.loads(args.debug_file.read_text())
    modules = data["modules"]
    by_name: dict[str, list[dict]] = defaultdict(list)
    exact: dict[tuple[str, str], dict] = {}
    for module in modules:
        by_name[module["name"]].append(module)
        exact[(module["name"], module.get("variant", ""))] = module

    starts = by_name[args.module]
    if args.variant:
        starts = [module for module in starts if module.get("variant") == args.variant]
    if not starts:
        raise SystemExit(f"module not found: {args.module} {args.variant or ''}")

    queue = deque((module["name"], module.get("variant", "")) for module in starts)
    visited = set()
    unresolved = set()
    disabled = {}
    while queue:
        key = queue.popleft()
        if key in visited:
            continue
        visited.add(key)
        module = exact.get(key)
        if module is None:
            unresolved.add(key)
            continue
        properties = module.get("properties", {})
        if properties.get("ForcedDisabled") is True:
            disabled[key] = properties.get("CheckedMissingDeps")
        for dependency in module.get("deps", []):
            name = dependency["name"]
            variant = dependency.get("variant", "")
            dep_key = (name, variant)
            if dep_key in exact:
                queue.append(dep_key)
            elif name in by_name:
                queue.extend(
                    (name, candidate.get("variant", ""))
                    for candidate in by_name[name]
                    if (name, candidate.get("variant", "")) in exact
                )
            else:
                unresolved.add(dep_key)

    print(f"reachable={len(visited)} unresolved={len(unresolved)} disabled={len(disabled)}")
    for name, variant in sorted(unresolved):
        print(f"UNRESOLVED\t{name}\t{variant}")
    for (name, variant), missing in sorted(disabled.items()):
        print(f"DISABLED\t{name}\t{variant}\t{missing}")
    return 1 if unresolved or disabled else 0


if __name__ == "__main__":
    raise SystemExit(main())
