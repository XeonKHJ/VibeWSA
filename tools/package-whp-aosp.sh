#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage: OUTPUT_DIRECTORY=/mnt/c/Users/<you>/AppData/Local/WsaWhp/images/b2 package-whp-aosp.sh

Packages aosp_whp_x86_64 into direct-boot WHP artifacts for crosvm:
  - kernel         (stock AOSP 17 GKI x86_64 kernel)
  - initrd.img     (vendor_ramdisk + generic ramdisk + #BOOTCONFIG trailer)
  - os.img         (raw GPT disk: system/product/system_ext/vendor/dlkms/odm + metadata/misc/frp)
  - userdata.img   (independent raw GPT disk: encrypted userdata)
  - kernel-cmdline.txt, manifest.txt, SHA256SUMS
  - apks/          (probe APKs when included)
  - host-tools/    (adb.exe only for non-user builds)

Optional environment:
  AOSP_SOURCE_ROOT
  OUTPUT_DIRECTORY
  WSA_PACKAGE_OVERWRITE=1
  WSA_PACKAGE_INCLUDE_DEV_TOOLS=0|1
  WSA_PACKAGE_INCLUDE_TEST_APKS=0|1
EOF
}

if [[ $# -ne 0 ]]; then
  usage
  exit 2
fi

aosp_root="${AOSP_SOURCE_ROOT:-$HOME/aosp/src}"
out_dir_rel="${OUT_DIR:-out}"
if [[ "$out_dir_rel" == /* ]]; then
  out_root="$out_dir_rel"
else
  out_root="$aosp_root/$out_dir_rel"
fi
product_out="$out_root/target/product/wsa_whp_x86_64"
output_dir="${OUTPUT_DIRECTORY:-}"
if [[ -z "$output_dir" ]]; then
  win_local="$(cmd.exe /c echo %LOCALAPPDATA% 2>/dev/null | tr -d '\r')"
  if [[ -n "$win_local" && "$win_local" != "%LOCALAPPDATA%" ]]; then
    output_dir="$(wslpath "$win_local")/WsaWhp/images/b2"
  else
    echo "OUTPUT_DIRECTORY is required" >&2
    exit 2
  fi
fi

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
unpack_bootimg="$out_root/host/linux-x86/bin/unpack_bootimg"
simg2img="$out_root/host/linux-x86/bin/simg2img"
adb_exe="$out_root/host/windows-x86/bin/adb.exe"
adb_win_api="$out_root/host/windows-x86/lib/AdbWinApi.dll"

build_type="$(sed -n 's/^ro.build.type=//p' "$product_out/system/build.prop")"
[[ -n "$build_type" ]] || {
  echo "Cannot determine AOSP build variant from $product_out/system/build.prop" >&2
  exit 1
}

if [[ "$build_type" == user ]]; then
  include_dev_tools="${WSA_PACKAGE_INCLUDE_DEV_TOOLS:-0}"
  include_test_apks="${WSA_PACKAGE_INCLUDE_TEST_APKS:-0}"
  if [[ -f "$script_dir/audit-whp-release.sh" ]]; then
    AOSP_SOURCE_ROOT="$aosp_root" bash "$script_dir/audit-whp-release.sh"
  fi
else
  include_dev_tools="${WSA_PACKAGE_INCLUDE_DEV_TOOLS:-1}"
  include_test_apks="${WSA_PACKAGE_INCLUDE_TEST_APKS:-1}"
fi

for req in \
    "$product_out/kernel" \
    "$product_out/vendor_boot.img" \
    "$product_out/init_boot.img" \
    "$product_out/vendor-bootconfig.img" \
    "$product_out/system.img" \
    "$product_out/product.img" \
    "$product_out/system_ext.img" \
    "$product_out/vendor.img" \
    "$product_out/vendor_dlkm.img" \
    "$product_out/odm.img" \
    "$product_out/odm_dlkm.img" \
    "$product_out/system_dlkm.img" \
    "$product_out/userdata.img" \
    "$unpack_bootimg" \
    "$simg2img"; do
  [[ -f "$req" ]] || {
    echo "Required AOSP WHP artifact is missing: $req" >&2
    exit 1
  }
done

command -v sgdisk >/dev/null 2>&1 || { echo "sgdisk is required" >&2; exit 1; }
command -v mkfs.ext4 >/dev/null 2>&1 || { echo "mkfs.ext4 is required" >&2; exit 1; }

if [[ -e "$output_dir/os.img" || -e "$output_dir/userdata.img" ]]; then
  if [[ "${WSA_PACKAGE_OVERWRITE:-0}" != 1 ]]; then
    echo "Output already exists in $output_dir; set WSA_PACKAGE_OVERWRITE=1" >&2
    exit 1
  fi
  rm -f -- "$output_dir/os.img" "$output_dir/userdata.img" "$output_dir/initrd.img" "$output_dir/kernel"
fi

mkdir -p "$output_dir" "$HOME/aosp/work"
rm -rf -- "$output_dir/host-tools" "$output_dir/apks"
[[ "$include_dev_tools" == 1 ]] && mkdir -p "$output_dir/host-tools"
[[ "$include_test_apks" == 1 ]] && mkdir -p "$output_dir/apks"

work_dir="$(mktemp -d "$HOME/aosp/work/whp-package.XXXXXX")"
cleanup() { rm -rf -- "$work_dir"; }
trap cleanup EXIT

# 1. Build direct-boot initrd.img = pad4(vendor_ramdisk00) + pad4(ramdisk) + bootconfig + #BOOTCONFIG\n
"$unpack_bootimg" --boot_img "$product_out/vendor_boot.img" --out "$work_dir/vendor_boot" >"$work_dir/vboot.info"
"$unpack_bootimg" --boot_img "$product_out/init_boot.img" --out "$work_dir/init_boot" >/dev/null

vendor_cmdline="$(sed -n 's/^vendor command line args: //p' "$work_dir/vboot.info")"
if [[ "$build_type" == user ]]; then
  full_cmdline="$vendor_cmdline console=ttynull"
else
  full_cmdline="$vendor_cmdline console=hvc0 earlycon=uart8250,io,0x3f8,115200"
fi
printf '%s\n' "$full_cmdline" > "$work_dir/kernel-cmdline.txt"

python3 - "$work_dir/vendor_boot/vendor_ramdisk00" "$work_dir/init_boot/ramdisk" \
          "$product_out/vendor-bootconfig.img" "$work_dir/initrd.img" "$build_type" <<'PY'
from pathlib import Path
import struct
import sys

vendor_rd = Path(sys.argv[1]).read_bytes()
init_rd = Path(sys.argv[2]).read_bytes()
bc_raw = Path(sys.argv[3]).read_text(encoding="utf-8")
out_initrd = Path(sys.argv[4])
build_type = sys.argv[5]

lines = [ln.strip() for ln in bc_raw.splitlines() if ln.strip()]
# Ensure wsa_whp identity is present
if not any(ln == "androidboot.hardware=wsa_whp" for ln in lines):
    raise SystemExit("vendor-bootconfig.img is missing androidboot.hardware=wsa_whp")
if not any(ln == "androidboot.fstab_suffix=wsa_whp" for ln in lines):
    raise SystemExit("vendor-bootconfig.img is missing androidboot.fstab_suffix=wsa_whp")

lines = [ln for ln in lines if not ln.startswith("androidboot.console=")]
if build_type != "user":
    lines.append("androidboot.console=hvc1")

# Deduplicate key=value entries (keeping the last occurrence so product overrides win);
# Linux bootconfig rejects duplicate '=' definitions with "Value is redefined".
dedup = {}
order = []
for ln in lines:
    key = ln.split("=", 1)[0].strip() if "=" in ln else ln
    if key not in dedup:
        order.append(key)
    dedup[key] = ln
lines = [dedup[k] for k in order]

bc_bytes = ("\n".join(lines) + "\n").encode("utf-8")
pad_len = (4 - (len(bc_bytes) % 4)) % 4
bc_padded = bc_bytes + (b"\x00" * pad_len)
csum = sum(bc_padded) & 0xFFFFFFFF
trailer = struct.pack("<II", len(bc_padded), csum) + b"#BOOTCONFIG\n"


def pad4(b: bytes) -> bytes:
    rem = len(b) % 4
    return b if rem == 0 else b + b"\x00" * (4 - rem)


out_initrd.write_bytes(pad4(vendor_rd) + pad4(init_rd) + bc_padded + trailer)
print(f"Built initrd.img: vendor_rd={len(vendor_rd)} init_rd={len(init_rd)} bootconfig={len(bc_padded)}B (build_type={build_type})")
PY

# 2. Build os.img (2800 MiB raw GPT) + userdata.img (4200 MiB raw GPT)
unsparse_image() {
  local src="$1"
  local dst="$2"
  if python3 - "$src" <<'PY'
import sys
with open(sys.argv[1], "rb") as f:
    is_sparse = int.from_bytes(f.read(4), "little") == 0xED26FF3A
raise SystemExit(0 if is_sparse else 1)
PY
  then
    "$simg2img" "$src" "$dst"
  else
    cp --sparse=always -- "$src" "$dst"
  fi
}

partition_start() {
  sgdisk --info="$2" "$1" | sed -n 's/First sector: \([0-9]*\).*/\1/p'
}

truncate -s 2800M "$work_dir/os.img"
sgdisk --zap-all \
  --new=1:2048:+1400M --typecode=1:8300 --change-name=1:system \
  --new=2:0:+360M --typecode=2:8300 --change-name=2:product \
  --new=3:0:+300M --typecode=3:8300 --change-name=3:system_ext \
  --new=4:0:+360M --typecode=4:8300 --change-name=4:vendor \
  --new=5:0:+64M --typecode=5:8300 --change-name=5:vendor_dlkm \
  --new=6:0:+32M --typecode=6:8300 --change-name=6:odm \
  --new=7:0:+32M --typecode=7:8300 --change-name=7:odm_dlkm \
  --new=8:0:+64M --typecode=8:8300 --change-name=8:system_dlkm \
  --new=9:0:+64M --typecode=9:8300 --change-name=9:metadata \
  --new=10:0:+8M --typecode=10:8300 --change-name=10:misc \
  --new=11:0:+8M --typecode=11:8300 --change-name=11:frp \
  "$work_dir/os.img" >/dev/null

partition_images=(
  "1:system.img:1400"
  "2:product.img:360"
  "3:system_ext.img:300"
  "4:vendor.img:360"
  "5:vendor_dlkm.img:64"
  "6:odm.img:32"
  "7:odm_dlkm.img:32"
  "8:system_dlkm.img:64"
)
for entry in "${partition_images[@]}"; do
  IFS=: read -r part img max_mib <<<"$entry"
  unsparse_image "$product_out/$img" "$work_dir/$img.raw"
  sector="$(partition_start "$work_dir/os.img" "$part")"
  sz="$(stat -c %s "$work_dir/$img.raw")"
  (( sz <= max_mib * 1024 * 1024 )) || { echo "$img exceeds ${max_mib}M" >&2; exit 1; }
  dd if="$work_dir/$img.raw" of="$work_dir/os.img" bs=1M seek=$((sector / 2048)) conv=notrunc,sparse status=none
done

truncate -s 64M "$work_dir/metadata.img"
mkfs.ext4 -q -F -L metadata "$work_dir/metadata.img"
meta_sector="$(partition_start "$work_dir/os.img" 9)"
dd if="$work_dir/metadata.img" of="$work_dir/os.img" bs=1M seek=$((meta_sector / 2048)) conv=notrunc,sparse status=none

truncate -s 4200M "$work_dir/userdata.img"
sgdisk --zap-all \
  --new=1:2048:+4096M --typecode=1:8300 --change-name=1:userdata \
  "$work_dir/userdata.img" >/dev/null
udata_sector="$(partition_start "$work_dir/userdata.img" 1)"
unsparse_image "$product_out/userdata.img" "$work_dir/userdata.raw"
dd if="$work_dir/userdata.raw" of="$work_dir/userdata.img" bs=1M seek=$((udata_sector / 2048)) conv=notrunc,sparse status=none

# Copy outputs cleanly; use Windows fsutil sparse if destination is under /mnt/c
copy_sparse_to_output() {
  local src="$1"
  local dst="$2"
  if [[ "$dst" == /mnt/[a-z]/* ]]; then
    local win_dst
    win_dst="$(wslpath -w "$dst")"
    rm -f -- "$dst"
    python3 - "$src" "$dst" "$win_dst" <<'PY'
import os, subprocess, sys
src, dst, win_dst = sys.argv[1], sys.argv[2], sys.argv[3]
size = os.path.getsize(src)
open(dst, "wb").close()
subprocess.run(["fsutil.exe", "sparse", "setflag", win_dst], check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
CHUNK = 1024 * 1024
zero = b"\x00" * CHUNK
with open(src, "rb") as fin, open(dst, "r+b") as fout:
    fout.truncate(size)
    off = 0
    while True:
        buf = fin.read(CHUNK)
        if not buf:
            break
        if buf != (zero if len(buf) == CHUNK else b"\x00" * len(buf)):
            fout.seek(off)
            fout.write(buf)
        off += len(buf)
PY
  else
    cp --sparse=always -- "$src" "$dst"
  fi
}

cp -- "$product_out/kernel" "$output_dir/kernel"
cp -- "$work_dir/initrd.img" "$output_dir/initrd.img"
cp -- "$work_dir/kernel-cmdline.txt" "$output_dir/kernel-cmdline.txt"
copy_sparse_to_output "$work_dir/os.img" "$output_dir/os.img"
copy_sparse_to_output "$work_dir/userdata.img" "$output_dir/userdata.img"

if [[ "$include_dev_tools" == 1 && -f "$adb_exe" && -f "$adb_win_api" ]]; then
  cp -- "$adb_exe" "$output_dir/host-tools/adb.exe"
  cp -- "$adb_win_api" "$output_dir/host-tools/AdbWinApi.dll"
fi

if [[ "$include_test_apks" == 1 ]]; then
  for apk in WsaDexProbe WsaNativeProbe WsaWebViewProbe WsaAudioProbe WsaNotifyProbe; do
    src_apk="$product_out/system/app/$apk/$apk.apk"
    if [[ -f "$src_apk" ]]; then
      cp -- "$src_apk" "$output_dir/apks/$apk.apk"
    fi
  done
fi

meta_offset_bytes=$((meta_sector * 512))
frp_sector="$(partition_start "$work_dir/os.img" 11)"
frp_end_bytes=$(( (frp_sector + 8 * 2048) * 512 ))
fingerprint="$(sed -n 's/^ro.system.build.fingerprint=//p' "$product_out/system/build.prop")"

cat > "$output_dir/manifest.txt" <<EOF
product=aosp_whp_x86_64
build_type=$build_type
fingerprint=$fingerprint
built_utc=$(date -u +%FT%TZ)
kernel_sha256=$(sha256sum "$work_dir/initrd.img" >/dev/null && sha256sum "$product_out/kernel" | cut -d' ' -f1)
initrd_sha256=$(sha256sum "$work_dir/initrd.img" | cut -d' ' -f1)
system_sha256=$(sha256sum "$work_dir/system.img.raw" | cut -d' ' -f1)
vendor_sha256=$(sha256sum "$work_dir/vendor.img.raw" | cut -d' ' -f1)
os_img_sha256=$(sha256sum "$work_dir/os.img" | cut -d' ' -f1)
userdata_img_sha256=$(sha256sum "$work_dir/userdata.img" | cut -d' ' -f1)
metadata_offset_bytes=$meta_offset_bytes
persistent_tail_end_bytes=$frp_end_bytes
EOF

{
  printf '%s  kernel\n' "$(sha256sum "$product_out/kernel" | cut -d' ' -f1)"
  printf '%s  initrd.img\n' "$(sha256sum "$work_dir/initrd.img" | cut -d' ' -f1)"
  printf '%s  kernel-cmdline.txt\n' "$(sha256sum "$work_dir/kernel-cmdline.txt" | cut -d' ' -f1)"
  printf '%s  os.img\n' "$(sha256sum "$work_dir/os.img" | cut -d' ' -f1)"
  printf '%s  userdata.img\n' "$(sha256sum "$work_dir/userdata.img" | cut -d' ' -f1)"
  if [[ "$include_test_apks" == 1 ]]; then
    for apk in WsaDexProbe WsaNativeProbe WsaWebViewProbe WsaAudioProbe WsaNotifyProbe; do
      if [[ -f "$output_dir/apks/$apk.apk" ]]; then
        printf '%s  apks/%s.apk\n' "$(sha256sum "$product_out/system/app/$apk/$apk.apk" | cut -d' ' -f1)" "$apk"
      fi
    done
  fi
} > "$output_dir/SHA256SUMS"

echo "DONE  WHP AOSP package ($build_type) ready in $output_dir"
cat "$output_dir/manifest.txt"
