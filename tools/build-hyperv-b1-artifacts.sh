#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage: build-hyperv-b1-artifacts.sh OUTPUT_DIRECTORY

Builds the B1 GRUB EFI application, kernel copy, static PID 1, and initramfs.

Optional environment:
  WSA_B1_KERNEL       Kernel used by the development probe
  WSA_B1_GRUB_ROOT    Extracted grub-common and grub-efi-amd64-bin root
  AOSP_SOURCE_ROOT    AOSP source root providing extract-ikconfig
EOF
}

if [[ $# -ne 1 ]]; then
  usage
  exit 2
fi

output_dir="$(realpath -m -- "$1")"
script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
init_source="$script_dir/hyperv-b1-init.c"
kernel="${WSA_B1_KERNEL:-/mnt/c/Program Files/WSL/tools/kernel}"
grub_root="${WSA_B1_GRUB_ROOT:-$HOME/.local/share/wsa/hyperv-b1-grub/root}"
aosp_root="${AOSP_SOURCE_ROOT:-$HOME/aosp/src}"
grub_mkimage="$grub_root/usr/bin/grub-mkimage"
grub_modules="$grub_root/usr/lib/grub/x86_64-efi"
extract_ikconfig="$aosp_root/out/host/linux-x86/bin/extract-ikconfig"

[[ -r "$kernel" ]] || {
  echo "B1 probe kernel is missing: $kernel" >&2
  exit 1
}
[[ -f "$init_source" ]] || {
  echo "B1 init source is missing: $init_source" >&2
  exit 1
}
[[ -x "$extract_ikconfig" ]] || {
  echo "extract-ikconfig is missing: $extract_ikconfig" >&2
  exit 1
}
command -v cc >/dev/null 2>&1 || {
  echo "A C compiler is required" >&2
  exit 1
}
command -v python3 >/dev/null 2>&1 || {
  echo "python3 is required" >&2
  exit 1
}
command -v gzip >/dev/null 2>&1 || {
  echo "gzip is required" >&2
  exit 1
}

if [[ ! -x "$grub_mkimage" || ! -d "$grub_modules" ]]; then
  grub_cache="${WSA_B1_GRUB_CACHE:-$HOME/.local/share/wsa/hyperv-b1-grub}"
  mkdir -p "$grub_cache/debs" "$grub_cache/root"
  (
    cd "$grub_cache/debs"
    apt-get download grub-common grub2-common grub-efi-amd64-bin
  )
  find "$grub_cache/debs" -maxdepth 1 -type f -name '*.deb' \
    -exec dpkg-deb -x {} "$grub_cache/root" \;
fi

[[ -x "$grub_mkimage" && -d "$grub_modules" ]] || {
  echo "GRUB EFI tools are unavailable below $grub_root" >&2
  exit 1
}

work_dir="$(mktemp -d "${TMPDIR:-/tmp}/wsa-b1.XXXXXX")"
cleanup() {
  rm -rf -- "$work_dir"
}
trap cleanup EXIT

"$extract_ikconfig" "$kernel" > "$work_dir/kernel.config"
required_configs=(
  CONFIG_EFI_STUB
  CONFIG_EFI_HANDOVER_PROTOCOL
  CONFIG_HYPERV
  CONFIG_HYPERV_STORAGE
  CONFIG_HYPERV_NET
  CONFIG_VSOCKETS
  CONFIG_HYPERV_VSOCKETS
  CONFIG_SCSI
  CONFIG_BLK_DEV_SD
  CONFIG_SERIAL_8250_CONSOLE
  CONFIG_DEVTMPFS
  CONFIG_RD_GZIP
)
for required in "${required_configs[@]}"; do
  grep -qx "$required=y" "$work_dir/kernel.config" || {
    echo "B1 probe kernel does not enable $required: $kernel" >&2
    exit 1
  }
done

mkdir -p "$work_dir/root" "$output_dir"
cc -static -s -O2 -Wall -Wextra \
  -o "$work_dir/root/init" "$init_source"

python3 - "$work_dir/root" "$work_dir/initramfs.cpio" <<'PY'
import os
import stat
import sys

root = os.fsencode(sys.argv[1])
destination = sys.argv[2]
inode = 0


def padded(length):
    return (4 - (length % 4)) % 4


def encode_entry(stream, name, mode, data=b""):
    global inode
    inode += 1
    encoded_name = os.fsencode(name) + b"\0"
    header = (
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
        len(encoded_name),
        0,
    )
    stream.write(b"070701")
    stream.write(b"".join(f"{value:08x}".encode() for value in header))
    stream.write(encoded_name)
    stream.write(b"\0" * padded(stream.tell()))
    stream.write(data)
    stream.write(b"\0" * padded(stream.tell()))


with open(destination, "wb") as archive:
    encode_entry(archive, ".", stat.S_IFDIR | 0o755)
    for directory in ("dev", "proc", "sys", "run", "tmp"):
        encode_entry(archive, directory, stat.S_IFDIR | 0o755)
    with open(os.path.join(root, b"init"), "rb") as stream:
        encode_entry(archive, "init", stat.S_IFREG | 0o755, stream.read())
    encode_entry(archive, "TRAILER!!!", 0)
    archive.write(b"\0" * padded(archive.tell()))
PY

gzip -9 -c "$work_dir/initramfs.cpio" > "$output_dir/initramfs.gz"

cat > "$work_dir/grub.cfg" <<'EOF'
serial --unit=0 --speed=115200 --word=8 --parity=no --stop=1
terminal_input serial
terminal_output serial
search --no-floppy --file /vmlinuz --set=root
echo "WSA_B1_PHASE=UEFI_GRUB_OK"
echo "WSA_B1_SECURE_BOOT=VM_LOCAL_OFF"
linux /vmlinuz console=ttyS0,115200n8 earlyprintk=ttyS0,115200 loglevel=7 rdinit=/init panic=-1
initrd /initramfs.gz
boot
EOF

"$grub_mkimage" \
  --output "$output_dir/BOOTX64.EFI" \
  --format x86_64-efi \
  --directory "$grub_modules" \
  --prefix '(hd0,gpt1)' \
  --config "$work_dir/grub.cfg" \
  echo fat gzio linux normal part_gpt search search_fs_file serial terminal

cp -- "$kernel" "$output_dir/vmlinuz"
cp -- "$work_dir/grub.cfg" "$output_dir/grub.cfg"
cp -- "$work_dir/root/init" "$output_dir/init"

cd "$output_dir"
sha256sum BOOTX64.EFI vmlinuz initramfs.gz init > SHA256SUMS

{
  echo "kernel=$kernel"
  echo "kernel_sha256=$(sha256sum vmlinuz | cut -d' ' -f1)"
  echo "grub=$("$grub_mkimage" --version)"
  echo "built_utc=$(date -u +%FT%TZ)"
  printf "required_config="
  printf "%s " "${required_configs[@]}"
  echo
} > manifest.txt

file BOOTX64.EFI vmlinuz initramfs.gz init
sha256sum -c SHA256SUMS
