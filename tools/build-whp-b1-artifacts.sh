#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage: build-whp-b1-artifacts.sh OUTPUT_DIRECTORY

Builds the WHP B1 direct-boot probe artifacts:
  - kernel (stock AOSP 17 GKI x86_64 kernel)
  - initramfs.gz (static PID 1 + stock GKI virtio_pci/virtio_console/virtio_blk modules)
  - SHA256SUMS and manifest.txt
EOF
}

if [[ $# -ne 1 ]]; then
  usage
  exit 2
fi

output_dir="$(realpath -m -- "$1")"
script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
init_source="$script_dir/whp-b1-init.c"
aosp_root="${AOSP_SOURCE_ROOT:-$HOME/aosp/src}"
product_out="${WSA_B1_PRODUCT_OUT:-$aosp_root/out/target/product/vsoc_x86_64_only}"
kernel="${WSA_B1_KERNEL:-$product_out/kernel}"
vendor_boot="${WSA_B1_VENDOR_BOOT:-$product_out/vendor_boot.img}"
unpack_bootimg="$aosp_root/out/host/linux-x86/bin/unpack_bootimg"
lz4="$aosp_root/out/host/linux-x86/bin/lz4"

for req in "$init_source" "$kernel" "$vendor_boot" "$unpack_bootimg" "$lz4"; do
  [[ -r "$req" ]] || {
    echo "Required WHP B1 input is missing: $req" >&2
    exit 1
  }
done
command -v cc >/dev/null 2>&1 || { echo "cc is required" >&2; exit 1; }
command -v python3 >/dev/null 2>&1 || { echo "python3 is required" >&2; exit 1; }
command -v gzip >/dev/null 2>&1 || { echo "gzip is required" >&2; exit 1; }

work_dir="$(mktemp -d "${TMPDIR:-/tmp}/wsa-whp-b1.XXXXXX")"
cleanup() { rm -rf -- "$work_dir"; }
trap cleanup EXIT

mkdir -p "$work_dir/root/lib/modules" "$work_dir/vboot" "$output_dir"

cc -static -s -O2 -Wall -Wextra -o "$work_dir/root/init" "$init_source"

"$unpack_bootimg" --boot_img "$vendor_boot" --out "$work_dir/vboot" >/dev/null
"$lz4" -dc "$work_dir/vboot/vendor_ramdisk00" > "$work_dir/vendor_ramdisk.cpio"

python3 - "$work_dir/vendor_ramdisk.cpio" "$work_dir/root" "$work_dir/initramfs.cpio" <<'PY'
import os
from pathlib import Path
import stat
import sys

vendor_cpio = Path(sys.argv[1]).read_bytes()
root_dir = Path(sys.argv[2])
dst_cpio = Path(sys.argv[3])

wanted_mods = {
    "lib/modules/virtio_pci_legacy_dev.ko",
    "lib/modules/virtio_pci_modern_dev.ko",
    "lib/modules/virtio_pci.ko",
    "lib/modules/virtio_console.ko",
    "lib/modules/virtio_blk.ko",
}
extracted = {}
i = 0
n = len(vendor_cpio)
while i + 110 <= n and vendor_cpio[i : i + 6] == b"070701":
    ns = int(vendor_cpio[i + 94 : i + 102], 16)
    fs = int(vendor_cpio[i + 54 : i + 62], 16)
    name = vendor_cpio[i + 110 : i + 110 + ns - 1].decode("utf-8", "replace")
    do = (i + 110 + ns + 3) & ~3
    i = (do + fs + 3) & ~3
    if name == "TRAILER!!!":
        break
    if name in wanted_mods:
        extracted[name] = vendor_cpio[do : do + fs]

missing = sorted(wanted_mods - set(extracted))
if missing:
    raise SystemExit(f"Missing required virtio modules in vendor_ramdisk00: {missing}")

inode = 0


def pad4(length: int) -> bytes:
    return b"\0" * ((4 - (length % 4)) % 4)


def write_entry(stream, name: str, mode: int, data: bytes = b"") -> None:
    global inode
    inode += 1
    enc = name.encode("utf-8") + b"\0"
    hdr = (
        inode,
        mode,
        0,
        0,
        2 if stat.S_ISDIR(mode) else 1,
        0,
        len(data),
        0,
        0,
        0,
        0,
        len(enc),
        0,
    )
    stream.write(b"070701")
    stream.write("".join(f"{v:08x}" for v in hdr).encode("ascii"))
    stream.write(enc)
    stream.write(pad4(stream.tell()))
    stream.write(data)
    stream.write(pad4(stream.tell()))


with dst_cpio.open("wb") as out:
    write_entry(out, ".", stat.S_IFDIR | 0o755)
    for d in ("dev", "proc", "sys", "run", "tmp", "lib", "lib/modules"):
        write_entry(out, d, stat.S_IFDIR | 0o755)
    init_bytes = (root_dir / "init").read_bytes()
    write_entry(out, "init", stat.S_IFREG | 0o755, init_bytes)
    for mod_name in sorted(extracted):
        write_entry(out, mod_name, stat.S_IFREG | 0o644, extracted[mod_name])
    write_entry(out, "TRAILER!!!", 0)
    out.write(pad4(out.tell()))
PY

gzip -9 -c "$work_dir/initramfs.cpio" > "$output_dir/initramfs.gz"
cp -- "$kernel" "$output_dir/kernel"
cp -- "$work_dir/root/init" "$output_dir/init"

cd "$output_dir"
sha256sum kernel initramfs.gz init > SHA256SUMS
cat > manifest.txt <<EOF
kernel=$kernel
vendor_boot=$vendor_boot
kernel_sha256=$(sha256sum kernel | cut -d' ' -f1)
initramfs_sha256=$(sha256sum initramfs.gz | cut -d' ' -f1)
built_utc=$(date -u +%FT%TZ)
EOF

sha256sum -c SHA256SUMS
echo "DONE  WHP B1 probe artifacts ready in $output_dir"
