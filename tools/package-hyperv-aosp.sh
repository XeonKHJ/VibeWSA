#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage: OUTPUT_DIRECTORY=/mnt/c/ProgramData/WsaHyperV/B2 package-hyperv-aosp.sh

Packages aosp_hyperv_x86_64 into two Hyper-V VHDX disks:
  - system VHDX: EFI System Partition + physical Android partitions
  - data VHDX: independent userdata

GRUB, qemu-img, dosfstools and mtools are extracted from Ubuntu packages into
user-local directories on first use; nothing is installed system-wide.

Optional environment:
  AOSP_SOURCE_ROOT
  OUTPUT_DIRECTORY
  WSA_GRUB_ROOT
  WSA_QEMU_ROOT
  WSA_FAT_ROOT
  WSA_MTOOLS_ROOT
  WSA_PACKAGE_OVERWRITE=1
  WSA_PACKAGE_INCLUDE_DEV_TOOLS=0|1
  WSA_PACKAGE_INCLUDE_TEST_APKS=0|1
  WSA_GPU_P=1

user builds omit dev tools and test APKs by default. userdebug builds keep them
for development acceptance unless explicitly disabled. WSA_GPU_P verifies and
records the Intel GPU-P userspace inputs only when packaging an E1 build.
EOF
}

if [[ $# -ne 0 ]]; then
  usage
  exit 2
fi

aosp_root="${AOSP_SOURCE_ROOT:-$HOME/aosp/src}"
product_out="$aosp_root/out/target/product/wsa_hyperv_x86_64"
output_dir="${OUTPUT_DIRECTORY:-/mnt/c/ProgramData/WsaHyperV/B2}"
script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
fstab_source="$aosp_root/vendor/wsa/wsa_hyperv_x86_64/fstab.wsa_hyperv"
gpu_driver_manifest="$aosp_root/vendor/wsa/wsa_hyperv_x86_64/gpu-driver/gpu-driver.manifest.txt"
local_tools="$HOME/.local/share/wsa/hyperv-b2-tools"
grub_root="${WSA_GRUB_ROOT:-$HOME/.local/share/wsa/hyperv-b1-grub/root}"
qemu_root="${WSA_QEMU_ROOT:-$HOME/.local/share/wsa/qemu-utils/root}"
fat_root="${WSA_FAT_ROOT:-$local_tools/dosfstools}"
mtools_root="${WSA_MTOOLS_ROOT:-$local_tools/mtools}"
qemu_lib="$qemu_root/usr/lib/x86_64-linux-gnu"
qemu_img="$qemu_root/usr/bin/qemu-img"
grub_mkimage="$grub_root/usr/bin/grub-mkimage"
grub_modules="$grub_root/usr/lib/grub/x86_64-efi"
mkfs_fat="$fat_root/usr/sbin/mkfs.fat"
mcopy="$mtools_root/usr/bin/mcopy"
mmd="$mtools_root/usr/bin/mmd"
unpack_bootimg="$aosp_root/out/host/linux-x86/bin/unpack_bootimg"
simg2img="$aosp_root/out/host/linux-x86/bin/simg2img"
lz4="$aosp_root/out/host/linux-x86/bin/lz4"
adb_exe="$aosp_root/out/host/windows-x86/bin/adb.exe"
adb_win_api="$aosp_root/out/host/windows-x86/lib/AdbWinApi.dll"
build_type="$(
  sed -n 's/^ro.build.type=//p' "$product_out/system/build.prop"
)"
if [[ "${WSA_GPU_P:-0}" == 1 || "${WSA_GPU_P:-0}" == true ]]; then
  gpu_p=1
elif [[ -z "${WSA_GPU_P:-}" || "${WSA_GPU_P:-0}" == 0 || "${WSA_GPU_P:-0}" == false ]]; then
  gpu_p=0
else
  echo "WSA_GPU_P must be 0, 1, false or true" >&2
  exit 1
fi
[[ -n "$build_type" ]] || {
  echo "Cannot determine AOSP build variant from system/build.prop" >&2
  exit 1
}
if [[ "$build_type" == user ]]; then
  include_dev_tools="${WSA_PACKAGE_INCLUDE_DEV_TOOLS:-0}"
  include_test_apks="${WSA_PACKAGE_INCLUDE_TEST_APKS:-0}"
  AOSP_SOURCE_ROOT="$aosp_root" bash "$script_dir/audit-hyperv-release.sh"
else
  include_dev_tools="${WSA_PACKAGE_INCLUDE_DEV_TOOLS:-1}"
  include_test_apks="${WSA_PACKAGE_INCLUDE_TEST_APKS:-1}"
fi
for option in include_dev_tools include_test_apks; do
  value="${!option}"
  [[ "$value" == 0 || "$value" == 1 ]] || {
    echo "$option must be 0 or 1" >&2
    exit 1
  }
done

if [[ "$gpu_p" == 1 ]]; then
  for required in \
      "$gpu_driver_manifest" \
      "$product_out/vendor/lib64/hw/vulkan.nexus.so" \
      "$product_out/vendor/lib64/libdxg.so" \
      "$product_out/vendor/lib64/libigc.so" \
      "$product_out/vendor/lib64/libigdgmm64.so" \
      "$product_out/vendor/lib64/libigdgmm2A_64.so" \
      "$product_out/vendor/lib64/libigdgmmstagingA_64.so"; do
    [[ -f "$required" ]] || {
      echo "Required E1 GPU-P artifact is missing: $required" >&2
      exit 1
    }
  done
  grep -qx "dxgkrnl_commit=973583ffa754d182305783311dfd0635c68f53a5" \
    "$aosp_root/vendor/wsa/wsa_hyperv_x86_64/kernel/manifest.txt" || {
    echo "The packaged kernel does not contain the pinned dxgkrnl build" >&2
    exit 1
  }
fi

for required in \
    "$product_out/kernel" \
    "$product_out/system.img" \
    "$product_out/product.img" \
    "$product_out/system_ext.img" \
    "$product_out/userdata.img" \
    "$product_out/vendor.img" \
    "$product_out/vendor_dlkm.img" \
    "$product_out/odm.img" \
    "$product_out/odm_dlkm.img" \
    "$product_out/system_dlkm.img" \
    "$fstab_source" \
    "$product_out/vendor_boot.img" \
    "$product_out/init_boot.img" \
    "$product_out/vendor-bootconfig.img" \
    "$unpack_bootimg" \
    "$simg2img" \
    "$lz4"; do
  [[ -f "$required" ]] || {
    echo "Required AOSP B2 artifact is missing: $required" >&2
    exit 1
  }
done

command -v sgdisk >/dev/null 2>&1 || {
  echo "sgdisk is required to create GPT layouts (Ubuntu package gdisk)" >&2
  exit 1
}
command -v mkfs.ext4 >/dev/null 2>&1 || {
  echo "mkfs.ext4 is required to initialize metadata (Ubuntu package e2fsprogs)" >&2
  exit 1
}

# ensure_deb_tool EXTRACT_ROOT DEB_DIRECTORY EXECUTABLE PACKAGE...
ensure_deb_tool() {
  local root="$1"
  local debs="$2"
  local executable="$3"
  shift 3
  if [[ -x "$executable" ]]; then
    return
  fi
  mkdir -p "$debs" "$root"
  (
    cd "$debs"
    apt-get download "$@"
  )
  find "$debs" -maxdepth 1 -type f -name '*.deb' \
    -exec dpkg-deb -x {} "$root" \;
  [[ -x "$executable" ]] || {
    echo "Failed to prepare local tool packages $* below $root" >&2
    exit 1
  }
}

ensure_deb_tool "$grub_root" "$(dirname "$grub_root")/debs" "$grub_mkimage" \
  grub-common grub2-common grub-efi-amd64-bin
[[ -d "$grub_modules" ]] || {
  echo "GRUB EFI modules are missing below $grub_root" >&2
  exit 1
}
ensure_deb_tool "$qemu_root" "$(dirname "$qemu_root")/debs" "$qemu_img" \
  qemu-utils libaio1t64 liburing2 libnuma1
missing_qemu_libs="$(
  env LD_LIBRARY_PATH="$qemu_lib" ldd "$qemu_img" | grep 'not found' || true
)"
[[ -z "$missing_qemu_libs" ]] || {
  echo "Local qemu-img is missing shared libraries:" >&2
  echo "$missing_qemu_libs" >&2
  exit 1
}
ensure_deb_tool "$fat_root" "$fat_root/debs" "$mkfs_fat" dosfstools
ensure_deb_tool "$mtools_root" "$mtools_root/debs" "$mcopy" mtools
[[ -x "$mmd" ]] || {
  echo "mmd is missing from $mtools_root" >&2
  exit 1
}

case "$output_dir" in
  /|"$HOME"|"$aosp_root")
    echo "Refusing unsafe B2 output directory: $output_dir" >&2
    exit 1
    ;;
esac

system_vhdx="$output_dir/wsa-b2-system.vhdx"
data_vhdx="$output_dir/wsa-b2-data.vhdx"
if [[ -e "$system_vhdx" || -e "$data_vhdx" ]]; then
  if [[ "${WSA_PACKAGE_OVERWRITE:-0}" != 1 ]]; then
    echo "B2 VHDX output already exists; set WSA_PACKAGE_OVERWRITE=1" >&2
    exit 1
  fi
  rm -f -- "$system_vhdx" "$data_vhdx"
fi

mkdir -p "$output_dir/host-tools" "$output_dir/apks"
rm -rf -- "$output_dir/host-tools" "$output_dir/apks"
if [[ "$include_dev_tools" == 1 ]]; then
  mkdir -p "$output_dir/host-tools"
fi
if [[ "$include_test_apks" == 1 ]]; then
  mkdir -p "$output_dir/apks"
fi
mkdir -p "$HOME/aosp/work"
work_dir="$(mktemp -d "$HOME/aosp/work/b2-package.XXXXXX")"
cleanup() {
  rm -rf -- "$work_dir"
}
trap cleanup EXIT

"$unpack_bootimg" --boot_img "$product_out/vendor_boot.img" \
  --out "$work_dir/vendor_boot" >/dev/null
"$unpack_bootimg" --boot_img "$product_out/init_boot.img" \
  --out "$work_dir/init_boot" >/dev/null

[[ -f "$work_dir/vendor_boot/vendor_ramdisk00" ]] || {
  echo "vendor_boot.img has no first vendor ramdisk" >&2
  exit 1
}
[[ -f "$work_dir/init_boot/ramdisk" ]] || {
  echo "init_boot.img has no generic ramdisk" >&2
  exit 1
}

"$lz4" -dc "$work_dir/vendor_boot/vendor_ramdisk00" \
  >"$work_dir/vendor.cpio"
"$lz4" -dc "$work_dir/init_boot/ramdisk" \
  >"$work_dir/init.cpio"

python3 - "$work_dir/vendor.cpio" "$fstab_source" <<'PY'
import sys
from pathlib import Path

archive_path = Path(sys.argv[1])
replacement = Path(sys.argv[2]).read_bytes()
archive = bytearray(archive_path.read_bytes())
target = b"first_stage_ramdisk/system/etc/fstab.wsa_hyperv"
offset = 0
found = False

while offset + 110 <= len(archive):
    while archive[offset : offset + 6] != b"070701":
        offset += 1
        if offset + 110 > len(archive):
            break
    if archive[offset : offset + 6] != b"070701":
        break

    header = offset
    name_size = int(archive[header + 94 : header + 102], 16)
    file_size = int(archive[header + 54 : header + 62], 16)
    name_start = header + 110
    name = bytes(archive[name_start : name_start + name_size - 1])
    data_start = (name_start + name_size + 3) & ~3
    data_end = data_start + file_size

    if name == target:
        original_size = data_end - data_start
        if len(replacement) > original_size:
            raise SystemExit(
                f"{target.decode()} grew from {original_size} to {len(replacement)} bytes"
            )
        archive[data_start:data_end] = (
            replacement + b" " * (original_size - len(replacement))
        )
        found = True
        break

    if name == b"TRAILER!!!":
        break
    offset = (data_end + 3) & ~3

if not found:
    raise SystemExit(f"CPIO entry not found: {target.decode()}")

if b"\r" in archive[data_start:data_end]:
    raise SystemExit("Hyper-V fstab still contains carriage returns")

archive_path.write_bytes(archive)
PY

cat "$work_dir/vendor.cpio" "$work_dir/init.cpio" \
  >"$work_dir/initramfs.cpio"

vendor_cmdline="$(
  "$unpack_bootimg" --boot_img "$product_out/vendor_boot.img" 2>/dev/null |
    sed -n 's/^vendor command line args: //p'
)"
bootconfig_args="$(
  tr '\n' ' ' <"$product_out/vendor-bootconfig.img"
)"
kernel_cmdline="$(printf '%s %s' "$vendor_cmdline" "$bootconfig_args" |
  sed -E 's/(^|[[:space:]])bootconfig([[:space:]]|$)/\1\2/g' |
  tr -s ' ')"
if [[ " $kernel_cmdline " != *" androidboot.force_normal_boot=1 "* ]]; then
  kernel_cmdline="$kernel_cmdline androidboot.force_normal_boot=1"
fi

grep -q 'androidboot.hardware=wsa_hyperv' <<<"$kernel_cmdline" || {
  echo "Hyper-V hardware bootconfig is absent from vendor_boot.img" >&2
  exit 1
}
grep -q 'androidboot.fstab_suffix=wsa_hyperv' <<<"$kernel_cmdline" || {
  echo "Hyper-V fstab bootconfig is absent from vendor_boot.img" >&2
  exit 1
}

cat >"$work_dir/grub.cfg" <<EOF
serial --unit=0 --speed=115200 --word=8 --parity=no --stop=1
terminal_input serial
terminal_output serial
search --no-floppy --file /vmlinuz --set=root
echo "WSA_B2_PHASE=UEFI_GRUB_OK"
linux /vmlinuz $kernel_cmdline
initrd /initramfs.cpio
boot
EOF

"$grub_mkimage" \
  --output "$work_dir/BOOTX64.EFI" \
  --format x86_64-efi \
  --directory "$grub_modules" \
  --prefix '(hd0,gpt1)' \
  --config "$work_dir/grub.cfg" \
  echo fat gzio linux normal part_gpt search search_fs_file serial terminal

truncate -s 256M "$work_dir/esp.img"
"$mkfs_fat" -n WSAEFI -F 32 "$work_dir/esp.img" >/dev/null
"$mmd" -i "$work_dir/esp.img" ::/EFI
"$mmd" -i "$work_dir/esp.img" ::/EFI/BOOT
"$mcopy" -i "$work_dir/esp.img" "$work_dir/BOOTX64.EFI" \
  ::/EFI/BOOT/BOOTX64.EFI
"$mcopy" -i "$work_dir/esp.img" "$product_out/kernel" ::/vmlinuz
"$mcopy" -i "$work_dir/esp.img" "$work_dir/initramfs.cpio" \
  ::/initramfs.cpio
"$mcopy" -i "$work_dir/esp.img" "$work_dir/grub.cfg" ::/grub.cfg

truncate -s 9G "$work_dir/system.raw"
sgdisk --zap-all \
  --new=1:2048:+256M --typecode=1:ef00 --change-name=1:ESP \
  --new=2:0:+1400M --typecode=2:8300 --change-name=2:system \
  --new=3:0:+360M --typecode=3:8300 --change-name=3:product \
  --new=4:0:+300M --typecode=4:8300 --change-name=4:system_ext \
  --new=5:0:+360M --typecode=5:8300 --change-name=5:vendor \
  --new=6:0:+32M --typecode=6:8300 --change-name=6:vendor_dlkm \
  --new=7:0:+32M --typecode=7:8300 --change-name=7:odm \
  --new=8:0:+32M --typecode=8:8300 --change-name=8:odm_dlkm \
  --new=9:0:+64M --typecode=9:8300 --change-name=9:system_dlkm \
  --new=10:0:+64M --typecode=10:8300 --change-name=10:metadata \
  --new=11:0:+8M --typecode=11:8300 --change-name=11:misc \
  --new=12:0:+8M --typecode=12:8300 --change-name=12:frp \
  "$work_dir/system.raw" >/dev/null
dd if="$work_dir/esp.img" of="$work_dir/system.raw" \
  bs=1M seek=1 conv=notrunc,sparse status=progress

partition_start() {
  local disk="$1"
  local number="$2"
  sgdisk --info="$number" "$disk" |
    sed -n 's/First sector: \([0-9]*\).*/\1/p'
}

assert_partition_name() {
  local disk="$1"
  local number="$2"
  local expected="$3"
  local actual
  actual="$(
    sgdisk --info="$number" "$disk" |
      sed -n "s/Partition name: '\(.*\)'/\1/p"
  )"
  [[ "$actual" == "$expected" ]] || {
    echo "GPT partition $number is named '$actual', expected '$expected'" >&2
    exit 1
  }
}

unsparse_image() {
  local source="$1"
  local destination="$2"
  if python3 - "$source" <<'PY'
import sys

with open(sys.argv[1], "rb") as stream:
    is_sparse = int.from_bytes(stream.read(4), "little") == 0xED26FF3A
raise SystemExit(0 if is_sparse else 1)
PY
  then
    "$simg2img" "$source" "$destination"
  else
    cp --sparse=always -- "$source" "$destination"
  fi
}

partition_images=(
  "2:system.img:1400"
  "3:product.img:360"
  "4:system_ext.img:300"
  "5:vendor.img:360"
  "6:vendor_dlkm.img:32"
  "7:odm.img:32"
  "8:odm_dlkm.img:32"
  "9:system_dlkm.img:64"
)
for entry in "${partition_images[@]}"; do
  IFS=: read -r partition image maximum_mib <<<"$entry"
  unsparse_image "$product_out/$image" "$work_dir/$image.raw"
  sector="$(partition_start "$work_dir/system.raw" "$partition")"
  image_bytes="$(stat -c %s "$work_dir/$image.raw")"
  (( image_bytes <= maximum_mib * 1024 * 1024 )) || {
    echo "$image exceeds its $maximum_mib MiB GPT partition" >&2
    exit 1
  }
  dd if="$work_dir/$image.raw" of="$work_dir/system.raw" \
    bs=1M seek=$((sector / 2048)) \
    conv=notrunc,sparse status=progress
done

truncate -s 64M "$work_dir/metadata.img"
mkfs.ext4 -q -F -L metadata "$work_dir/metadata.img"
truncate -s 9G "$work_dir/data.raw"
sgdisk --zap-all \
  --new=1:2048:+8192M --typecode=1:8300 --change-name=1:userdata \
  "$work_dir/data.raw" >/dev/null

for entry in \
    2:system \
    3:product \
    4:system_ext \
    5:vendor \
    6:vendor_dlkm \
    7:odm \
    8:odm_dlkm \
    9:system_dlkm \
    10:metadata \
    11:misc \
    12:frp; do
  IFS=: read -r number name <<<"$entry"
  assert_partition_name "$work_dir/system.raw" "$number" "$name"
done
assert_partition_name "$work_dir/data.raw" 1 userdata

metadata_sector="$(partition_start "$work_dir/system.raw" 10)"
userdata_sector="$(partition_start "$work_dir/data.raw" 1)"
for sector in "$metadata_sector" "$userdata_sector"; do
  [[ -n "$sector" ]] || {
    echo "Could not determine data partition start" >&2
    exit 1
  }
  (( sector % 2048 == 0 )) || {
    echo "Data partition is not MiB-aligned: sector $sector" >&2
    exit 1
  }
done

dd if="$work_dir/metadata.img" of="$work_dir/system.raw" \
  bs=1M seek=$((metadata_sector / 2048)) \
  conv=notrunc,sparse status=progress
unsparse_image "$product_out/userdata.img" "$work_dir/userdata.raw"
dd if="$work_dir/userdata.raw" of="$work_dir/data.raw" \
  bs=1M seek=$((userdata_sector / 2048)) \
  conv=notrunc,sparse status=progress

python3 - "$work_dir/system.raw" "$work_dir/data.raw" <<'PY'
import os
import sys

os.sync()
for path in sys.argv[1:]:
    descriptor = os.open(path, os.O_RDONLY)
    try:
        os.posix_fadvise(
            descriptor,
            0,
            0,
            os.POSIX_FADV_DONTNEED,
        )
    finally:
        os.close(descriptor)
PY

env LD_LIBRARY_PATH="$qemu_lib" "$qemu_img" convert \
  -p -m 1 -T none -S 4M -f raw -O vhdx -o block_size=2097152 \
  "$work_dir/system.raw" "$system_vhdx"
env LD_LIBRARY_PATH="$qemu_lib" "$qemu_img" convert \
  -p -m 1 -T none -S 4M -f raw -O vhdx -o block_size=2097152 \
  "$work_dir/data.raw" "$data_vhdx"

if [[ "$include_dev_tools" == 1 ]]; then
  [[ -x "$adb_exe" ]] ||
    { echo "Windows ADB is missing: $adb_exe" >&2; exit 1; }
  [[ -f "$adb_win_api" ]] ||
    { echo "Windows ADB support DLL is missing: $adb_win_api" >&2; exit 1; }
  cp -- "$adb_exe" "$output_dir/host-tools/adb.exe"
  cp -- "$adb_win_api" "$output_dir/host-tools/AdbWinApi.dll"
fi

if [[ "$include_test_apks" == 1 ]]; then
  for package in WsaDexProbe WsaNativeProbe WsaWebViewProbe; do
    apk="$(
      find "$product_out" -type f -name "${package}.apk" -print -quit
    )"
    [[ -n "$apk" ]] || {
      echo "Validation probe APK is missing: $package" >&2
      exit 1
    }
    cp -- "$apk" "$output_dir/apks/${package}.apk"
  done
fi

cp -- "$work_dir/grub.cfg" "$output_dir/grub.cfg"
cp -- "$work_dir/BOOTX64.EFI" "$output_dir/BOOTX64.EFI"
cp -- "$work_dir/initramfs.cpio" "$output_dir/initramfs.cpio"
cp -- "$product_out/kernel" "$output_dir/vmlinuz"
cp -- "$aosp_root/vendor/wsa/wsa_hyperv_x86_64/kernel/manifest.txt" \
  "$output_dir/kernel-manifest.txt"
rm -f -- "$output_dir/gpu-driver-manifest.txt"
if [[ "$gpu_p" == 1 ]]; then
  cp -- "$gpu_driver_manifest" "$output_dir/gpu-driver-manifest.txt"
fi

{
  echo "product=aosp_hyperv_x86_64-cp4a-$build_type"
  echo "system_vhdx=$system_vhdx"
  echo "data_vhdx=$data_vhdx"
  echo "include_dev_tools=$include_dev_tools"
  echo "include_test_apks=$include_test_apks"
  echo "gpu_p=$gpu_p"
  echo "kernel_cmdline=$kernel_cmdline"
  echo "system_sha256=$(sha256sum "$product_out/system.img" | cut -d' ' -f1)"
  echo "vendor_sha256=$(sha256sum "$product_out/vendor.img" | cut -d' ' -f1)"
  echo "userdata_sha256=$(sha256sum "$product_out/userdata.img" | cut -d' ' -f1)"
  echo "packaged_utc=$(date -u +%FT%TZ)"
} >"$output_dir/manifest.txt"

(
  cd "$output_dir"
  sha_inputs=(
    wsa-b2-system.vhdx \
    wsa-b2-data.vhdx \
    BOOTX64.EFI \
    grub.cfg \
    initramfs.cpio \
    vmlinuz
  )
  if [[ "$include_dev_tools" == 1 ]]; then
    sha_inputs+=(
      host-tools/adb.exe
      host-tools/AdbWinApi.dll
    )
  fi
  if [[ "$include_test_apks" == 1 ]]; then
    sha_inputs+=(
      apks/WsaDexProbe.apk
      apks/WsaNativeProbe.apk
      apks/WsaWebViewProbe.apk
    )
  fi
  if [[ "$gpu_p" == 1 ]]; then
    sha_inputs+=(gpu-driver-manifest.txt kernel-manifest.txt)
  fi
  sha256sum "${sha_inputs[@]}" >SHA256SUMS
)

env LD_LIBRARY_PATH="$qemu_lib" "$qemu_img" info "$system_vhdx"
env LD_LIBRARY_PATH="$qemu_lib" "$qemu_img" info "$data_vhdx"
sgdisk --print "$work_dir/system.raw"
sgdisk --print "$work_dir/data.raw"
(
  cd "$output_dir"
  sha256sum -c SHA256SUMS
)
