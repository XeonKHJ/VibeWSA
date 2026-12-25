#!/usr/bin/env python3
import argparse
import hashlib
import os
import stat
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path, PurePosixPath


def run_git(git_dir: Path, *args: str, capture_output: bool = True) -> bytes:
    env = os.environ.copy()
    env["GIT_NO_LAZY_FETCH"] = "1"
    result = subprocess.run(
        ["git", f"--git-dir={git_dir}", *args],
        check=True,
        stdout=subprocess.PIPE if capture_output else None,
        env=env,
    )
    return result.stdout if capture_output else b""


def tree_entries(git_dir: Path, revision: str) -> list[tuple[str, str, str, str]]:
    raw = run_git(git_dir, "ls-tree", "-rz", "--full-tree", revision)
    entries = []
    for record in raw.split(b"\0"):
        if not record:
            continue
        metadata, path_bytes = record.split(b"\t", 1)
        mode, object_type, object_id = metadata.decode("ascii").split(" ", 2)
        path = os.fsdecode(path_bytes)
        parts = PurePosixPath(path).parts
        if not parts or path.startswith("/") or any(part in ("", ".", "..") for part in parts):
            raise RuntimeError(f"unsafe Git path: {path!r}")
        entries.append((mode, object_type, object_id, path))
    return entries


def read_file_chunks(path: Path):
    with path.open("rb") as stream:
        while True:
            chunk = stream.read(1024 * 1024)
            if not chunk:
                return
            yield chunk


def seed_blob(object_root: Path, expected_id: str, path: Path, symlink: bool) -> None:
    if symlink:
        value = os.fsencode(os.readlink(path))
        chunks = (value,)
        size = len(value)
    else:
        chunks = read_file_chunks(path)
        size = path.stat().st_size

    digest = hashlib.sha1()
    digest.update(f"blob {size}\0".encode("ascii"))
    compressor = zlib.compressobj(level=1)
    descriptor, temporary_name = tempfile.mkstemp(prefix="tmp_obj_", dir=object_root)

    try:
        with os.fdopen(descriptor, "wb") as output:
            output.write(compressor.compress(f"blob {size}\0".encode("ascii")))
            for chunk in chunks:
                digest.update(chunk)
                output.write(compressor.compress(chunk))
            output.write(compressor.flush())

        actual_id = digest.hexdigest()
        if actual_id != expected_id:
            raise RuntimeError(
                f"archive content does not match Git tree for {path}: "
                f"expected {expected_id}, got {actual_id}"
            )

        destination_dir = object_root / expected_id[:2]
        destination_dir.mkdir(parents=True, exist_ok=True)
        destination = destination_dir / expected_id[2:]
        if destination.exists():
            Path(temporary_name).unlink()
        else:
            os.chmod(temporary_name, 0o444)
            os.replace(temporary_name, destination)
    except BaseException:
        temporary_path = Path(temporary_name)
        if temporary_path.exists():
            temporary_path.unlink()
        raise


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Seed a partial-clone Git object database from a verified archive."
    )
    parser.add_argument("--git-dir", type=Path, required=True)
    parser.add_argument("--work-tree", type=Path, required=True)
    parser.add_argument("--revision", required=True)
    args = parser.parse_args()

    git_dir = args.git_dir.resolve(strict=True)
    work_tree = args.work_tree.resolve(strict=True)
    if git_dir == work_tree or git_dir.is_relative_to(work_tree):
        raise RuntimeError("Git directory must be outside the work tree")

    commit = run_git(git_dir, "rev-parse", f"{args.revision}^{{commit}}").decode().strip()
    object_root_text = run_git(git_dir, "rev-parse", "--git-path", "objects").decode().strip()
    object_root = Path(object_root_text)
    if not object_root.is_absolute():
        object_root = (Path.cwd() / object_root).resolve()
    object_root = object_root.resolve()

    entries = tree_entries(git_dir, commit)
    expected_files: set[str] = set()
    total_bytes = 0
    for index, (mode, object_type, object_id, relative_path) in enumerate(entries, 1):
        if object_type != "blob":
            raise RuntimeError(f"unsupported tree entry for {relative_path}: {object_type}")

        file_path = work_tree / Path(relative_path)
        if not file_path.exists() and not file_path.is_symlink():
            raise RuntimeError(f"archive is missing {relative_path}")

        file_stat = file_path.lstat()
        if mode == "120000":
            if not stat.S_ISLNK(file_stat.st_mode):
                raise RuntimeError(f"expected symlink: {relative_path}")
            symlink = True
            size = len(os.fsencode(os.readlink(file_path)))
        elif mode in ("100644", "100755"):
            if not stat.S_ISREG(file_stat.st_mode):
                raise RuntimeError(f"expected regular file: {relative_path}")
            symlink = False
            size = file_stat.st_size
        else:
            raise RuntimeError(f"unsupported file mode {mode} for {relative_path}")

        seed_blob(object_root, object_id, file_path, symlink)
        expected_files.add(relative_path)
        total_bytes += size
        if index % 1000 == 0 or index == len(entries):
            print(f"seeded {index}/{len(entries)} files", flush=True)

    unexpected = []
    for root, _, files in os.walk(work_tree, followlinks=False):
        root_path = Path(root)
        for name in files:
            full_path = root_path / name
            relative_path = full_path.relative_to(work_tree).as_posix()
            if relative_path != ".git" and relative_path not in expected_files:
                unexpected.append(relative_path)
    if unexpected:
        raise RuntimeError(f"archive contains unexpected files: {unexpected[:10]}")

    git_link = work_tree / ".git"
    if git_link.exists() or git_link.is_symlink():
        if not git_link.is_symlink() or git_link.resolve() != git_dir:
            raise RuntimeError(f"refusing to replace existing {git_link}")
    else:
        git_link.symlink_to(os.path.relpath(git_dir, work_tree), target_is_directory=True)

    env = os.environ.copy()
    env["GIT_NO_LAZY_FETCH"] = "1"
    subprocess.run(
        [
            "git",
            f"--git-dir={git_dir}",
            f"--work-tree={work_tree}",
            "reset",
            "--hard",
            commit,
        ],
        check=True,
        env=env,
    )
    status = subprocess.run(
        ["git", "-C", str(work_tree), "status", "--porcelain", "--untracked-files=all"],
        check=True,
        stdout=subprocess.PIPE,
        env=env,
    ).stdout
    if status:
        raise RuntimeError(f"recovered work tree is dirty:\n{status.decode(errors='replace')}")

    print(
        f"verified {len(entries)} files ({total_bytes} bytes) at {commit}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        print(f"error: {error}", file=sys.stderr)
        raise SystemExit(1)
