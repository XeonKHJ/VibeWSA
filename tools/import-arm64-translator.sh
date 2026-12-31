#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage:
  import-arm64-translator.sh --input <sysimg.zip|system.img|dir> [--output <staging-dir>] [--expected-sdk <int>] [--allow-sdk-mismatch]
  import-arm64-translator.sh --verify-only <staging-dir> [--expected-sdk <int>] [--allow-sdk-mismatch]

Extracts and validates Google libndk_translation (Berberis ARM64 NativeBridge)
and its companion arm64 guest/proxy runtime libraries from a user-supplied local
Android x86_64 system image archive or image into an untracked local staging
directory (default: $HOME/aosp/arm64-translator). No proprietary binaries are
placed inside the Git repository or tracked AOSP projects.
EOF
}

mode="import"
input_path=""
output_dir="${WSA_ARM64_TRANSLATOR_DIR:-$HOME/aosp/arm64-translator}"
expected_sdk="37"
allow_sdk_mismatch=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --input)
      [[ $# -ge 2 ]] || { usage; exit 2; }
      input_path="$2"
      shift 2
      ;;
    --output)
      [[ $# -ge 2 ]] || { usage; exit 2; }
      output_dir="$2"
      shift 2
      ;;
    --verify-only)
      [[ $# -ge 2 ]] || { usage; exit 2; }
      mode="verify"
      output_dir="$2"
      shift 2
      ;;
    --expected-sdk)
      [[ $# -ge 2 ]] || { usage; exit 2; }
      expected_sdk="$2"
      shift 2
      ;;
    --allow-sdk-mismatch)
      allow_sdk_mismatch=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      usage
      exit 2
      ;;
  esac
done

aosp_root="${AOSP_SOURCE_ROOT:-$HOME/aosp/src}"
out_dir_rel="${OUT_DIR:-out}"
if [[ "$out_dir_rel" == /* ]]; then
  host_bin="$out_dir_rel/host/linux-x86/bin"
else
  host_bin="$aosp_root/$out_dir_rel/host/linux-x86/bin"
fi
if [[ -d "$host_bin" ]]; then
  export PATH="$host_bin:$PATH"
fi

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
repo_root="$(cd -- "$script_dir/.." && pwd -P)"

verify_staging_dir() {
  local stage_dir="$1"
  local exp_sdk="$2"
  local allow_mismatch="$3"
  python3 - "$stage_dir" "$exp_sdk" "$allow_mismatch" <<'PY'
import hashlib
import json
import os
import struct
import sys
from pathlib import Path

stage_dir = Path(sys.argv[1]).resolve()
expected_sdk = sys.argv[2].strip()
allow_sdk_mismatch = sys.argv[3] == "1"

sys_dir = stage_dir / "system"
manifest_path = stage_dir / "manifest.json"
sums_path = stage_dir / "SHA256SUMS"

if not sys_dir.is_dir():
    raise SystemExit(f"FAIL: missing system directory in {stage_dir}")
if not manifest_path.is_file() or not sums_path.is_file():
    raise SystemExit(f"FAIL: missing manifest.json or SHA256SUMS in {stage_dir}")

EM_X86_64 = 62
EM_AARCH64 = 183
PT_LOAD = 1
PT_DYNAMIC = 2
SHT_DYNSYM = 11
DT_STRTAB = 5
DT_SYMTAB = 6
DT_STRSZ = 10
DT_HASH = 4
DT_GNU_HASH = 0x6FFFFEF5


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        while True:
            b = f.read(1024 * 1024)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def parse_elf64(path: Path):
    data = path.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF":
        raise ValueError(f"{path}: not an ELF binary")
    ei_class, ei_data = data[4], data[5]
    if ei_class != 2 or ei_data != 1:
        raise ValueError(f"{path}: expected 64-bit little-endian ELF (got class={ei_class}, data={ei_data})")
    (
        e_type,
        e_machine,
        e_version,
        e_entry,
        e_phoff,
        e_shoff,
        e_flags,
        e_ehsize,
        e_phentsize,
        e_phnum,
        e_shentsize,
        e_shnum,
        e_shstrndx,
    ) = struct.unpack("<HHIQQQIHHHHHH", data[16:64])
    return data, e_type, e_machine, e_phoff, e_phentsize, e_phnum, e_shoff, e_shentsize, e_shnum


def vaddr_to_offset(loads, vaddr: int, size: int = 4) -> int:
    for p_vaddr, p_filesz, p_offset in loads:
        if p_vaddr <= vaddr and (vaddr - p_vaddr) + size <= p_filesz:
            return p_offset + (vaddr - p_vaddr)
    raise ValueError(f"virtual address 0x{vaddr:x} not mapped in PT_LOAD segments")


def inspect_native_bridge_itf(path: Path) -> int:
    data, _, e_machine, e_phoff, e_phentsize, e_phnum, e_shoff, e_shentsize, e_shnum = parse_elf64(path)
    if e_machine != EM_X86_64:
        raise ValueError(f"{path}: expected EM_X86_64 (62), got {e_machine}")

    loads = []
    dyn_off = None
    dyn_sz = 0
    for i in range(e_phnum):
        po = e_phoff + i * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack(
            "<IIQQQQQQ", data[po:po + 56]
        )
        if p_type == PT_LOAD:
            loads.append((p_vaddr, p_filesz, p_offset))
        elif p_type == PT_DYNAMIC:
            dyn_off, dyn_sz = p_offset, p_filesz

    sym_vaddr = None
    # Prefer SHT_DYNSYM when section headers are present
    if e_shoff and e_shnum and e_shentsize >= 64 and e_shoff + e_shnum * e_shentsize <= len(data):
        sections = []
        for i in range(e_shnum):
            so = e_shoff + i * e_shentsize
            sections.append(struct.unpack("<IIQQQQIIQQ", data[so:so + 64]))
        for sh in sections:
            sh_type, sh_offset, sh_size, sh_link, sh_entsize = sh[1], sh[4], sh[5], sh[6], sh[9]
            if sh_type == SHT_DYNSYM and sh_link < len(sections):
                str_sh = sections[sh_link]
                strtab = data[str_sh[4]:str_sh[4] + str_sh[5]]
                entsz = sh_entsize or 24
                for off in range(sh_offset, sh_offset + sh_size, entsz):
                    st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack(
                        "<IBBHQQ", data[off:off + 24]
                    )
                    end = strtab.find(b"\x00", st_name)
                    name = strtab[st_name:end if end >= 0 else len(strtab)]
                    if name == b"NativeBridgeItf":
                        if st_shndx == 0 or st_value == 0:
                            raise ValueError("NativeBridgeItf is undefined in .dynsym")
                        sym_vaddr = st_value
                        break

    # Fallback to PT_DYNAMIC if section headers were stripped
    if sym_vaddr is None and dyn_off is not None:
        dt = {}
        for off in range(dyn_off, dyn_off + dyn_sz, 16):
            d_tag, d_val = struct.unpack("<qQ", data[off:off + 16])
            if d_tag == 0:
                break
            dt[d_tag] = d_val
        if DT_SYMTAB in dt and DT_STRTAB in dt and DT_STRSZ in dt:
            str_off = vaddr_to_offset(loads, dt[DT_STRTAB], dt[DT_STRSZ])
            strtab = data[str_off:str_off + dt[DT_STRSZ]]
            sym_off = vaddr_to_offset(loads, dt[DT_SYMTAB], 24)
            max_syms = max(1, (str_off - sym_off) // 24) if str_off > sym_off else 4096
            for i in range(min(max_syms, 32768)):
                so = sym_off + i * 24
                if so + 24 > len(data):
                    break
                st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack("<IBBHQQ", data[so:so + 24])
                if st_name >= len(strtab):
                    continue
                end = strtab.find(b"\x00", st_name)
                name = strtab[st_name:end if end >= 0 else len(strtab)]
                if name == b"NativeBridgeItf" and st_shndx != 0 and st_value != 0:
                    sym_vaddr = st_value
                    break

    if sym_vaddr is None:
        raise ValueError(f"{path}: missing exported NativeBridgeItf symbol")

    itf_off = vaddr_to_offset(loads, sym_vaddr, 4)
    version = struct.unpack("<I", data[itf_off:itf_off + 4])[0]
    if not (2 <= version <= 9):
        raise ValueError(
            f"{path}: NativeBridgeCallbacks version {version} is incompatible with Android 17 (expected 2..9)"
        )
    return version


manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
src_sdk = str(manifest.get("source_sdk", "") or "").strip()
if expected_sdk and src_sdk and src_sdk != expected_sdk and not allow_sdk_mismatch:
    raise SystemExit(
        f"FAIL: source SDK {src_sdk} does not match expected SDK {expected_sdk} (pass --allow-sdk-mismatch to override)"
    )

# Verify SHA256SUMS covers all regular files
recorded = {}
for line in sums_path.read_text(encoding="utf-8").splitlines():
    line = line.strip()
    if not line:
        continue
    digest, rel = line.split("  ", 1)
    recorded[rel] = digest

actual_regular = {}
symlink_count = 0
forbidden_exts = (".apk", ".apex", ".jar", ".dex")

for root, dirs, files in os.walk(sys_dir, followlinks=False):
    root_p = Path(root)
    for entry in list(dirs) + list(files):
        p = root_p / entry
        rel = p.relative_to(stage_dir).as_posix()
        if any(rel.lower().endswith(ext) for ext in forbidden_exts):
            raise SystemExit(f"FAIL: forbidden package artifact in translator staging dir: {rel}")
        if p.is_symlink():
            symlink_count += 1
            target = os.readlink(p)
            if target.startswith("/"):
                if not target.startswith("/system/"):
                    raise SystemExit(f"FAIL: absolute symlink {rel} -> {target} escapes /system/")
            else:
                resolved = (p.parent / target).resolve()
                try:
                    resolved.relative_to(sys_dir)
                except ValueError:
                    raise SystemExit(f"FAIL: relative symlink {rel} -> {target} escapes staging system/")
        elif p.is_file():
            actual_regular[rel] = sha256_file(p)

if set(recorded.keys()) != set(actual_regular.keys()):
    missing = sorted(set(recorded.keys()) - set(actual_regular.keys()))[:5]
    extra = sorted(set(actual_regular.keys()) - set(recorded.keys()))[:5]
    raise SystemExit(f"FAIL: SHA256SUMS file set mismatch (missing={missing}, extra={extra})")

for rel, digest in recorded.items():
    if actual_regular[rel] != digest:
        raise SystemExit(f"FAIL: SHA-256 mismatch for {rel}: expected {digest}, got {actual_regular[rel]}")

main_so = sys_dir / "lib64" / "libndk_translation.so"
if not main_so.is_file():
    raise SystemExit("FAIL: missing system/lib64/libndk_translation.so")
nb_version = inspect_native_bridge_itf(main_so)

# Verify host x86_64 binaries & proxies
x86_count = 0
proxy_count = 0
for p in list((sys_dir / "lib64").glob("*.so")) + list((sys_dir / "bin").glob("*")):
    if p.is_symlink() or p.is_dir():
        continue
    _, _, mach, *_ = parse_elf64(p)
    if mach != EM_X86_64:
        raise SystemExit(f"FAIL: host binary {p.relative_to(stage_dir)} has ELF machine {mach} (expected EM_X86_64=62)")
    x86_count += 1
    if "proxy" in p.name:
        proxy_count += 1

if proxy_count < 10:
    raise SystemExit(f"FAIL: expected >=10 ARM64->x86_64 NDK proxy libraries in system/lib64, found {proxy_count}")

# Verify guest arm64 libraries & binaries
arm64_lib_dir = sys_dir / "lib64" / "arm64"
if not arm64_lib_dir.is_dir():
    raise SystemExit("FAIL: missing system/lib64/arm64 directory")

required_arm64_libs = [
    "libc.so",
    "libm.so",
    "libdl.so",
    "liblog.so",
    "libandroid.so",
    "libEGL.so",
    "libGLESv2.so",
    "libGLESv3.so",
    "libvulkan.so",
    "libnativewindow.so",
    "libjnigraphics.so",
    "libaaudio.so",
    "libOpenSLES.so",
    "libz.so",
]
for req in required_arm64_libs:
    cand = arm64_lib_dir / req
    if not (cand.exists() or cand.is_symlink()):
        raise SystemExit(f"FAIL: missing required guest ARM64 NDK library system/lib64/arm64/{req}")

arm64_count = 0
for sub in (arm64_lib_dir, sys_dir / "bin" / "arm64"):
    if not sub.exists():
        continue
    for root, _, files in os.walk(sub, followlinks=False):
        for fn in files:
            p = Path(root) / fn
            if p.is_symlink():
                continue
            raw_head = p.read_bytes()[:4]
            if raw_head != b"\x7fELF":
                continue
            _, _, mach, *_ = parse_elf64(p)
            if mach != EM_AARCH64:
                raise SystemExit(
                    f"FAIL: guest ARM64 file {p.relative_to(stage_dir)} has ELF machine {mach} (expected EM_AARCH64=183)"
                )
            arm64_count += 1

if arm64_count < len(required_arm64_libs):
    raise SystemExit(f"FAIL: insufficient guest EM_AARCH64 ELF files ({arm64_count})")

# Verify ld.config.arm64.txt and binfmt_misc descriptors
ld_cfg = sys_dir / "etc" / "ld.config.arm64.txt"
if not ld_cfg.is_file():
    raise SystemExit("FAIL: missing system/etc/ld.config.arm64.txt")

for bname in ("arm64_exe", "arm64_dyn"):
    bf = sys_dir / "etc" / "binfmt_misc" / bname
    if not bf.is_file():
        raise SystemExit(f"FAIL: missing system/etc/binfmt_misc/{bname}")
    btxt = bf.read_text(encoding="utf-8", errors="replace").strip()
    if "\\xb7" not in btxt.lower() or ":/system/bin/" not in btxt:
        raise SystemExit(f"FAIL: invalid arm64 binfmt_misc rule in {bname}: {btxt}")
    parts = btxt.split(":")
    if len(parts) < 7:
        raise SystemExit(f"FAIL: malformed binfmt_misc rule in {bname}: {btxt}")
    runner_rel = parts[6].lstrip("/")
    runner_file = stage_dir / runner_rel
    if not (runner_file.is_file() or runner_file.is_symlink()):
        raise SystemExit(f"FAIL: binfmt_misc runner {runner_rel} referenced by {bname} is missing from staging dir")

print(
    f"PASS  Verified ARM64 translator staging dir: {stage_dir} "
    f"(NativeBridgeCallbacks=v{nb_version}, x86_64_elfs={x86_count}, arm64_elfs={arm64_count}, "
    f"symlinks={symlink_count}, sdk={src_sdk or 'unspecified'})"
)
PY
}

if [[ "$mode" == "verify" ]]; then
  verify_staging_dir "$output_dir" "$expected_sdk" "$allow_sdk_mismatch"
  exit 0
fi

[[ -n "$input_path" ]] || {
  echo "--input is required unless --verify-only is used" >&2
  usage
  exit 2
}
[[ -e "$input_path" ]] || {
  echo "Input path does not exist: $input_path" >&2
  exit 1
}

# Guard against accidentally writing proprietary binaries inside the Git repo or tracked AOSP tree
abs_out="$(python3 -c 'import os,sys; print(os.path.abspath(sys.argv[1]))' "$output_dir")"
abs_repo="$(python3 -c 'import os,sys; print(os.path.abspath(sys.argv[1]))' "$repo_root")"
if [[ "$abs_out" == "$abs_repo" || "$abs_out" == "$abs_repo/"* ]]; then
  echo "Refusing to stage proprietary ARM64 translator binaries inside Git repository ($abs_repo)" >&2
  exit 1
fi
if [[ -d "$aosp_root/.repo" ]]; then
  abs_aosp="$(python3 -c 'import os,sys; print(os.path.abspath(sys.argv[1]))' "$aosp_root")"
  if [[ "$abs_out" == "$abs_aosp/vendor/wsa" || "$abs_out" == "$abs_aosp/vendor/wsa/"* ]]; then
    echo "Refusing to stage proprietary ARM64 translator binaries inside $abs_aosp/vendor/wsa" >&2
    exit 1
  fi
fi

mkdir -p "$HOME/aosp/work"
work_dir="$(mktemp -d "$HOME/aosp/work/import-arm64.XXXXXX")"
cleanup() {
  rm -rf -- "$work_dir"
}
trap cleanup EXIT

extract_raw_fs() {
  local raw_img="$1"
  local dest_root="$2"
  mkdir -p "$dest_root"

  local fs_kind
  fs_kind="$(python3 - "$raw_img" <<'PY'
import struct, sys
with open(sys.argv[1], "rb") as f:
    hdr = f.read(4096)
if len(hdr) >= 0x404 and struct.unpack("<I", hdr[0x400:0x404])[0] == 0xE0F5E1E2:
    print("erofs")
elif len(hdr) >= 0x43A and struct.unpack("<H", hdr[0x438:0x43A])[0] == 0xEF53:
    print("ext4")
else:
    print("unknown")
PY
)"
  if [[ "$fs_kind" == "erofs" ]]; then
    command -v fsck.erofs >/dev/null 2>&1 || {
      echo "fsck.erofs is required to extract EROFS system.img (set AOSP_SOURCE_ROOT or install erofs-utils)" >&2
      exit 1
    }
    fsck.erofs --extract="$dest_root" --overwrite "$raw_img" >/dev/null
  elif [[ "$fs_kind" == "ext4" ]]; then
    command -v debugfs >/dev/null 2>&1 || {
      echo "debugfs is required to extract ext4 system.img (set AOSP_SOURCE_ROOT or install e2fsprogs)" >&2
      exit 1
    }
    local prefix=""
    if debugfs -R "stat /system/lib64/libndk_translation.so" "$raw_img" 2>/dev/null | grep -q "Inode:"; then
      prefix="/system"
    fi
    mkdir -p "$dest_root/system"
    debugfs -R "rdump ${prefix}/lib64 $dest_root/system" "$raw_img" >/dev/null 2>&1
    debugfs -R "rdump ${prefix}/bin $dest_root/system" "$raw_img" >/dev/null 2>&1
    debugfs -R "rdump ${prefix}/etc $dest_root/system" "$raw_img" >/dev/null 2>&1
    debugfs -R "dump ${prefix}/build.prop $dest_root/system/build.prop" "$raw_img" >/dev/null 2>&1 || true
  else
    echo "Unsupported filesystem magic in $raw_img (expected EROFS or ext4)" >&2
    exit 1
  fi
}

unwrap_image_to_fs_partition() {
  local in_img="$1"
  local out_fs_img="$2"

  # 1. Android sparse image -> unsparse first
  if python3 - "$in_img" <<'PY'
import struct, sys
with open(sys.argv[1], "rb") as f:
    b = f.read(4)
raise SystemExit(0 if len(b) == 4 and struct.unpack("<I", b)[0] == 0xED26FF3A else 1)
PY
  then
    command -v simg2img >/dev/null 2>&1 || {
      echo "simg2img is required to unsparse $in_img" >&2
      exit 1
    }
    simg2img "$in_img" "$work_dir/unsparsed.img"
    in_img="$work_dir/unsparsed.img"
  fi

  # 2. Slice GPT and/or Android LP ('0PLA') super dynamic partition if present
  python3 - "$in_img" "$out_fs_img" <<'PY'
import shutil
import struct
import sys

src_path, dst_path = sys.argv[1], sys.argv[2]

with open(src_path, "rb") as f:
    head = f.read(4 * 1024 * 1024)

# Direct EROFS or ext4?
if (len(head) >= 0x404 and struct.unpack("<I", head[0x400:0x404])[0] == 0xE0F5E1E2) or (
    len(head) >= 0x43A and struct.unpack("<H", head[0x438:0x43A])[0] == 0xEF53
):
    if src_path != dst_path:
        shutil.copyfile(src_path, dst_path)
    raise SystemExit(0)

super_off = 0
direct_gpt_part = None

if len(head) >= 1024 and head[512:520] == b"EFI PART":
    part_lba = struct.unpack("<Q", head[512 + 72:512 + 80])[0]
    num_parts, entry_sz = struct.unpack("<II", head[512 + 80:512 + 88])
    for i in range(min(num_parts, 128)):
        off = part_lba * 512 + i * entry_sz
        if off + entry_sz > len(head):
            break
        first_lba, last_lba = struct.unpack("<QQ", head[off + 32:off + 48])
        if first_lba == 0:
            continue
        pname = head[off + 56:off + 128].decode("utf-16le", errors="ignore").rstrip("\x00")
        if pname in ("system", "system_a"):
            direct_gpt_part = (first_lba * 512, (last_lba - first_lba + 1) * 512)
            break
        if pname == "super":
            super_off = first_lba * 512

if direct_gpt_part is not None:
    start_b, len_b = direct_gpt_part
    with open(src_path, "rb") as fin, open(dst_path, "wb") as fout:
        fin.seek(start_b)
        rem = len_b
        while rem > 0:
            chunk = fin.read(min(4 * 1024 * 1024, rem))
            if not chunk:
                break
            fout.write(chunk)
            rem -= len(chunk)
    raise SystemExit(0)

with open(src_path, "rb") as fin:
    fin.seek(super_off)
    lp_buf = fin.read(256 * 1024)

idx = lp_buf.find(b"0PLA")
if idx < 0:
    raise SystemExit(f"Could not locate EROFS, ext4, GPT system, or LP super metadata in {src_path}")

magic, major, minor, hdr_size = struct.unpack("<4sHHI", lp_buf[idx:idx + 12])
p_off, p_num, p_esz = struct.unpack("<III", lp_buf[idx + 80:idx + 92])
e_off, e_num, e_esz = struct.unpack("<III", lp_buf[idx + 92:idx + 104])
tbase = idx + hdr_size
extents = [
    struct.unpack("<QIQI", lp_buf[tbase + e_off + i * e_esz:tbase + e_off + (i + 1) * e_esz])
    for i in range(e_num)
]

sys_ranges = []
for i in range(p_num):
    po = tbase + p_off + i * p_esz
    pname = lp_buf[po:po + 36].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
    attrs, first_ext, num_ext, _ = struct.unpack("<IIII", lp_buf[po + 36:po + 52])
    if pname in ("system", "system_a") and num_ext > 0:
        for ei in range(first_ext, first_ext + num_ext):
            ns, tt, td, ts = extents[ei]
            sys_ranges.append((super_off + td * 512, ns * 512))
        break

if not sys_ranges:
    raise SystemExit(f"No system/system_a logical partition found in LP metadata of {src_path}")

with open(src_path, "rb") as fin, open(dst_path, "wb") as fout:
    for start_b, len_b in sys_ranges:
        fin.seek(start_b)
        rem = len_b
        while rem > 0:
            chunk = fin.read(min(4 * 1024 * 1024, rem))
            if not chunk:
                raise SystemExit(f"Truncated super image while slicing system extent at {start_b}")
            fout.write(chunk)
            rem -= len(chunk)
PY
}

src_root=""
ext_prop=""

if [[ -d "$input_path" ]]; then
  src_root="$input_path"
elif [[ "$input_path" == *.zip ]]; then
  command -v unzip >/dev/null 2>&1 || { echo "unzip is required" >&2; exit 1; }
  sys_entry="$(unzip -Z1 "$input_path" | grep -E '(^|/)system\.img$' | head -n 1 || true)"
  if [[ -n "$sys_entry" ]]; then
    prop_entry="$(unzip -Z1 "$input_path" | grep -E '(^|/)build\.prop$' | head -n 1 || true)"
    if [[ -n "$prop_entry" ]]; then
      unzip -p "$input_path" "$prop_entry" > "$work_dir/archive-build.prop"
      ext_prop="$work_dir/archive-build.prop"
    fi
    unzip -p "$input_path" "$sys_entry" > "$work_dir/extracted-system.img"
    unwrap_image_to_fs_partition "$work_dir/extracted-system.img" "$work_dir/fs-system.img"
    extract_raw_fs "$work_dir/fs-system.img" "$work_dir/fs_root"
    src_root="$work_dir/fs_root"
  else
    mkdir -p "$work_dir/unzipped"
    unzip -q "$input_path" -d "$work_dir/unzipped"
    src_root="$work_dir/unzipped"
  fi
elif [[ "$input_path" == *.tar.gz || "$input_path" == *.tgz || "$input_path" == *.tar || "$input_path" == *.tar.xz ]]; then
  mkdir -p "$work_dir/untarred"
  tar -xf "$input_path" -C "$work_dir/untarred"
  src_root="$work_dir/untarred"
else
  unwrap_image_to_fs_partition "$input_path" "$work_dir/fs-system.img"
  extract_raw_fs "$work_dir/fs-system.img" "$work_dir/fs_root"
  src_root="$work_dir/fs_root"
fi

if [[ -d "$src_root/system/lib64" && ! -L "$src_root/system" ]]; then
  sys_src="$src_root/system"
elif [[ -d "$src_root/lib64" ]]; then
  sys_src="$src_root"
else
  found_so="$(find "$src_root" -maxdepth 4 -name 'libndk_translation.so' 2>/dev/null | head -n 1 || true)"
  [[ -n "$found_so" ]] || {
    echo "Could not locate lib64/libndk_translation.so in $input_path" >&2
    exit 1
  }
  sys_src="$(cd -- "$(dirname -- "$found_so")/.." && pwd -P)"
fi

stage_tmp="$work_dir/stage_out"
mkdir -p \
  "$stage_tmp/system/bin" \
  "$stage_tmp/system/etc/binfmt_misc" \
  "$stage_tmp/system/etc/init" \
  "$stage_tmp/system/lib64"

# 1. Copy host x86_64 libndk_translation*.so, libberberis*.so, and libproxy_arm64_to_x86_64_*.so
shopt -s nullglob
host_libs=(
  "$sys_src/lib64"/libndk_translation*.so
  "$sys_src/lib64"/libberberis*.so
  "$sys_src/lib64"/libproxy_arm64_to_x86_64_*.so
)
(( ${#host_libs[@]} > 0 )) || {
  echo "No libndk_translation*.so libraries found under $sys_src/lib64" >&2
  exit 1
}
cp -P -- "${host_libs[@]}" "$stage_tmp/system/lib64/"

# 2. Copy guest ARM64 runtime & proxy target libraries (/system/lib64/arm64/**)
[[ -d "$sys_src/lib64/arm64" ]] || {
  echo "Missing $sys_src/lib64/arm64 directory in input image" >&2
  exit 1
}
cp -a -- "$sys_src/lib64/arm64" "$stage_tmp/system/lib64/arm64"

# 3. Copy host binfmt_misc runner binaries & guest /system/bin/arm64
runners=("$sys_src/bin"/ndk_translation_* "$sys_src/bin"/berberis_program_runner_*)
(( ${#runners[@]} > 0 )) || {
  echo "Missing ndk_translation program runner under $sys_src/bin" >&2
  exit 1
}
cp -P -- "${runners[@]}" "$stage_tmp/system/bin/"
if [[ -d "$sys_src/bin/arm64" ]]; then
  cp -a -- "$sys_src/bin/arm64" "$stage_tmp/system/bin/arm64"
fi

# 4. Copy ld.config.arm64.txt, binfmt_misc descriptors, cpuinfo.arm64, and init .rc
[[ -f "$sys_src/etc/ld.config.arm64.txt" ]] || {
  echo "Missing $sys_src/etc/ld.config.arm64.txt in input image" >&2
  exit 1
}
cp -P -- "$sys_src/etc/ld.config.arm64.txt" "$stage_tmp/system/etc/ld.config.arm64.txt"

arm64_bm=("$sys_src/etc/binfmt_misc"/arm64_*)
(( ${#arm64_bm[@]} >= 2 )) || {
  echo "Missing arm64_exe / arm64_dyn under $sys_src/etc/binfmt_misc" >&2
  exit 1
}
cp -P -- "${arm64_bm[@]}" "$stage_tmp/system/etc/binfmt_misc/"

for opt_cpu in "$sys_src/etc"/cpuinfo.arm64*; do
  cp -P -- "$opt_cpu" "$stage_tmp/system/etc/"
done
if [[ -d "$sys_src/etc/berberis" ]]; then
  cp -a -- "$sys_src/etc/berberis" "$stage_tmp/system/etc/berberis"
fi
for opt_rc in "$sys_src/etc/init"/*ndk_translation*.rc "$sys_src/etc/init"/*berberis*.rc; do
  cp -P -- "$opt_rc" "$stage_tmp/system/etc/init/"
done
rmdir --ignore-fail-on-non-empty "$stage_tmp/system/etc/init" 2>/dev/null || true
shopt -u nullglob

# Normalize permissions cleanly (0755 for dirs & bin/*, 0644 for libs & etc/*)
find "$stage_tmp/system" -type d -exec chmod 0755 {} +
find "$stage_tmp/system/lib64" "$stage_tmp/system/etc" -type f -exec chmod 0644 {} +
find "$stage_tmp/system/bin" -type f -exec chmod 0755 {} +

prop_file=""
if [[ -f "$sys_src/build.prop" ]]; then
  prop_file="$sys_src/build.prop"
elif [[ -f "$sys_src/etc/build.prop" ]]; then
  prop_file="$sys_src/etc/build.prop"
elif [[ -n "$ext_prop" && -f "$ext_prop" ]]; then
  prop_file="$ext_prop"
fi

# Generate deterministic SHA256SUMS and manifest.json
python3 - "$stage_tmp" "$input_path" "$prop_file" <<'PY'
import datetime
import hashlib
import json
import os
import sys
from pathlib import Path

stage_dir = Path(sys.argv[1]).resolve()
input_path = Path(sys.argv[2]).resolve()
prop_path = Path(sys.argv[3]) if sys.argv[3] else None


def sha256_file(p: Path) -> str:
    h = hashlib.sha256()
    with p.open("rb") as f:
        while True:
            b = f.read(1024 * 1024)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


props = {}
if prop_path and prop_path.is_file():
    for ln in prop_path.read_text(encoding="utf-8", errors="replace").splitlines():
        ln = ln.strip()
        if not ln or ln.startswith("#") or "=" not in ln:
            continue
        k, v = ln.split("=", 1)
        props[k.strip()] = v.strip()

regular_sums = []
symlinks = []
for root, dirs, files in os.walk(stage_dir / "system", followlinks=False):
    dirs.sort()
    files.sort()
    rp = Path(root)
    for d in dirs:
        dp = rp / d
        if dp.is_symlink():
            symlinks.append({"path": dp.relative_to(stage_dir).as_posix(), "target": os.readlink(dp)})
    for fn in files:
        fp = rp / fn
        rel = fp.relative_to(stage_dir).as_posix()
        if fp.is_symlink():
            symlinks.append({"path": rel, "target": os.readlink(fp)})
        elif fp.is_file():
            regular_sums.append((rel, sha256_file(fp)))

regular_sums.sort(key=lambda x: x[0])
symlinks.sort(key=lambda x: x["path"])

sums_text = "".join(f"{digest}  {rel}\n" for rel, digest in regular_sums)
(stage_dir / "SHA256SUMS").write_text(sums_text, encoding="utf-8", newline="\n")
bundle_sha256 = hashlib.sha256(sums_text.encode("utf-8")).hexdigest()

manifest = {
    "schema": "wsa.arm64_translator.v1",
    "imported_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    "input_name": input_path.name,
    "source_sdk": props.get("ro.system.build.version.sdk") or props.get("ro.build.version.sdk") or "",
    "source_sdk_full": props.get("ro.system.build.version.sdk_full") or props.get("ro.build.version.sdk_full") or "",
    "source_release": props.get("ro.system.build.version.release") or props.get("ro.build.version.release") or "",
    "source_fingerprint": props.get("ro.system.build.fingerprint") or props.get("ro.build.fingerprint") or "",
    "berberis_version": props.get("ro.berberis.version", ""),
    "berberis_flags": props.get("ro.berberis.flags", "accurate-sigsegv"),
    "native_bridge_library": "libndk_translation.so",
    "regular_file_count": len(regular_sums),
    "symlink_count": len(symlinks),
    "bundle_sha256": bundle_sha256,
    "symlinks": symlinks,
}
(stage_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n")
PY

# Run full ELF / NativeBridgeCallbacks / ABI verification before committing to output_dir
verify_staging_dir "$stage_tmp" "$expected_sdk" "$allow_sdk_mismatch"

rm -rf -- "$output_dir"
mkdir -p "$(dirname -- "$output_dir")"
mv -- "$stage_tmp" "$output_dir"
echo "DONE  Imported ARM64 translator into $output_dir"
