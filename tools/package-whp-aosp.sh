#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage: OUTPUT_DIRECTORY=/mnt/c/Users/<you>/AppData/Local/WsaWhp/images/b2 package-whp-aosp.sh

Packages aosp_whp_x86_64 into direct-boot WHP artifacts for crosvm:
  - kernel         (stock AOSP 17 GKI x86_64 kernel)
  - initrd.img     (vendor_ramdisk + generic ramdisk + #BOOTCONFIG trailer)
  - os.img         (100% read-only raw GPT disk: system/product/system_ext/vendor/dlkms/odm)
  - userdata.img   (writable sparse raw GPT disk: encrypted userdata + metadata/misc/frp)
  - kernel-cmdline.txt, manifest.txt, SHA256SUMS
  - apks/          (probe APKs when included)
  - host-tools/    (adb.exe only for non-user builds)

Optional environment:
  AOSP_SOURCE_ROOT
  OUTPUT_DIRECTORY
  WSA_PACKAGE_OVERWRITE=1
  WSA_PACKAGE_INCLUDE_DEV_TOOLS=0|1
  WSA_PACKAGE_INCLUDE_TEST_APKS=0|1
  WSA_ENABLE_ARM64_TRANSLATION=0|1
  WSA_ARM64_TRANSLATOR_DIR (default: $HOME/aosp/arm64-translator)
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
# Strip any legacy/inherited androidboot.serialno= token and supply a CDD Section 3.2.2
# compliant alphanumeric fallback (^[A-Za-z0-9]{6,20}$) on kernel cmdline so direct crosvm
# runners work out of the box while wsa-daemon overrides it with a per-install persistent serial.
vendor_cmdline_clean=""
for tok in $vendor_cmdline; do
  case "$tok" in
    androidboot.serialno=*) continue ;;
  esac
  vendor_cmdline_clean+="${vendor_cmdline_clean:+ }$tok"
done
if [[ "$build_type" == user ]]; then
  full_cmdline="$vendor_cmdline_clean androidboot.serialno=WSAWHP000001 console=ttynull"
else
  full_cmdline="$vendor_cmdline_clean androidboot.serialno=WSAWHP000001 console=hvc0 earlycon=uart8250,io,0x3f8,115200"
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

# Android init loads bootconfig before /proc/cmdline into write-once ro.boot.*;
# never lock androidboot.serialno inside initrd bootconfig so host runtime can supply
# a per-installation CDD-compliant serial via kernel cmdline.
lines = [
    ln for ln in lines
    if not ln.startswith("androidboot.console=") and not ln.startswith("androidboot.serialno=")
]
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

# 2. Build 100% read-only os.img (2640 MiB raw GPT: partitions 1..8 EROFS)
#    + writable persistent userdata.img (4280 MiB sparse GPT: userdata + metadata/misc/frp)
truncate -s 2640M "$work_dir/os.img"
sgdisk --zap-all \
  --new=1:2048:+1400M --typecode=1:8300 --change-name=1:system \
  --new=2:0:+360M --typecode=2:8300 --change-name=2:product \
  --new=3:0:+300M --typecode=3:8300 --change-name=3:system_ext \
  --new=4:0:+360M --typecode=4:8300 --change-name=4:vendor \
  --new=5:0:+64M --typecode=5:8300 --change-name=5:vendor_dlkm \
  --new=6:0:+32M --typecode=6:8300 --change-name=6:odm \
  --new=7:0:+32M --typecode=7:8300 --change-name=7:odm_dlkm \
  --new=8:0:+64M --typecode=8:8300 --change-name=8:system_dlkm \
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

enable_arm64="${WSA_ENABLE_ARM64_TRANSLATION:-0}"
arm64_translator_dir="${WSA_ARM64_TRANSLATOR_DIR:-$HOME/aosp/arm64-translator}"
arm64_bundle_sha256="none"

shared_sys_inter="$out_root/soong/.intermediates/build/make/target/product/generic/aosp_shared_system_image/android_common"
prod_inter="$(compgen -G "$out_root/soong/.intermediates/build/soong/fsgen/aosp_whp_x86_64_generated_product_image/*" | head -n 1 || true)"
build_image_bin="$out_root/host/linux-x86/bin/build_image"
[[ -d "$shared_sys_inter/system/system" && -f "$shared_sys_inter/prop" && -n "$prod_inter" && -d "$prod_inter/product/etc" && -f "$prod_inter/prop" && -x "$build_image_bin" ]] || {
  echo "Missing aosp_shared_system_image or aosp_whp_x86_64_generated_product_image staging intermediates under $out_root" >&2
  exit 1
}

cp -a -- "$shared_sys_inter/system" "$work_dir/sys_root"
cp -a -- "$prod_inter/product" "$work_dir/prod_root"

# Ensure optional H2/H3 addon mountpoint stubs exist in base read-only EROFS partitions
mkdir -p \
  "$work_dir/sys_root/system/bin/arm64" \
  "$work_dir/prod_root/priv-app" \
  "$work_dir/prod_root/app" \
  "$work_dir/prod_root/framework" \
  "$work_dir/prod_root/etc" \
  "$work_dir/prod_root/lib64"

staged_sys_build_type="$(sed -n 's/^ro.build.type=//p' "$work_dir/sys_root/system/build.prop" | head -n 1)"
[[ "$staged_sys_build_type" == "$build_type" ]] || {
  echo "Stale aosp_shared_system_image intermediate: ro.build.type=$staged_sys_build_type != $build_type" >&2
  exit 1
}

has_imported_binfmt_rc=0
manifest_json_arg=""
if [[ "$enable_arm64" == 1 ]]; then
  expected_sdk="$(sed -n 's/^ro.system.build.version.sdk=//p' "$product_out/system/build.prop" | head -n 1)"
  [[ -n "$expected_sdk" ]] || expected_sdk="37"
  AOSP_SOURCE_ROOT="$aosp_root" OUT_DIR="$out_dir_rel" \
    bash "$script_dir/import-arm64-translator.sh" --verify-only "$arm64_translator_dir" --expected-sdk "$expected_sdk"

  cp -a -- "$arm64_translator_dir/system/." "$work_dir/sys_root/system/"
  if grep -rq 'arm64_exe' "$arm64_translator_dir/system/etc/init" 2>/dev/null; then
    has_imported_binfmt_rc=1
  fi
  manifest_json_arg="$arm64_translator_dir/manifest.json"
  arm64_bundle_sha256="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["bundle_sha256"])' "$manifest_json_arg")"
fi

# Deterministically synchronize /system/build.prop and /product/etc/build.prop for both
# WSA_ENABLE_ARM64_TRANSLATION=1 and WSA_ENABLE_ARM64_TRANSLATION=0 regardless of which
# flags were active when AOSP product_out was compiled.
python3 - "$enable_arm64" "$work_dir/sys_root/system/build.prop" "$work_dir/prod_root/etc/build.prop" "$manifest_json_arg" "$has_imported_binfmt_rc" <<'PY'
import json
import sys
from pathlib import Path

enable = sys.argv[1] == "1"
sys_prop_path = Path(sys.argv[2])
prod_prop_path = Path(sys.argv[3])
manifest_arg = sys.argv[4]
has_rc = sys.argv[5] == "1"

if enable:
    manifest = json.loads(Path(manifest_arg).read_text(encoding="utf-8"))
    berberis_flags = manifest.get("berberis_flags") or "accurate-sigsegv"
    berberis_ver = manifest.get("berberis_version") or ""
    common_overrides = {
        "ro.product.cpu.abi": "x86_64",
        "ro.product.cpu.abilist": "x86_64,arm64-v8a",
        "ro.product.cpu.abilist32": "",
        "ro.product.cpu.abilist64": "x86_64,arm64-v8a",
        "ro.dalvik.vm.isa.arm64": "x86_64",
        "ro.dalvik.vm.native.bridge": "libndk_translation.so",
        "ro.enable.native.bridge.exec": "1",
        "ro.berberis.flags": berberis_flags,
    }
    if berberis_ver:
        common_overrides["ro.berberis.version"] = berberis_ver
    sys_overrides = {
        "ro.system.product.cpu.abilist": "x86_64,arm64-v8a",
        "ro.system.product.cpu.abilist32": "",
        "ro.system.product.cpu.abilist64": "x86_64,arm64-v8a",
        **common_overrides,
    }
    if not has_rc:
        sys_overrides["ro.vendor.wsa.arm64_binfmt_rc"] = "1"
    prod_overrides = {
        "ro.product.product.cpu.abilist": "x86_64,arm64-v8a",
        "ro.product.product.cpu.abilist32": "",
        "ro.product.product.cpu.abilist64": "x86_64,arm64-v8a",
        **common_overrides,
    }
    remove_keys = set()
    if has_rc:
        remove_keys.add("ro.vendor.wsa.arm64_binfmt_rc")
else:
    common_overrides = {
        "ro.product.cpu.abi": "x86_64",
        "ro.product.cpu.abilist": "x86_64",
        "ro.product.cpu.abilist32": "",
        "ro.product.cpu.abilist64": "x86_64",
        "ro.dalvik.vm.native.bridge": "0",
    }
    sys_overrides = {
        "ro.system.product.cpu.abilist": "x86_64",
        "ro.system.product.cpu.abilist32": "",
        "ro.system.product.cpu.abilist64": "x86_64",
        **common_overrides,
    }
    prod_overrides = {
        "ro.product.product.cpu.abilist": "x86_64",
        "ro.product.product.cpu.abilist32": "",
        "ro.product.product.cpu.abilist64": "x86_64",
        **common_overrides,
    }
    remove_keys = {
        "ro.dalvik.vm.isa.arm64",
        "ro.enable.native.bridge.exec",
        "ro.berberis.flags",
        "ro.berberis.version",
        "ro.vendor.wsa.arm64_binfmt_rc",
    }


def rewrite_prop(prop_path: Path, overrides: dict[str, str], drop_keys: set[str]) -> None:
    seen = set()
    out_lines = []
    for ln in prop_path.read_text(encoding="utf-8", errors="replace").splitlines():
        stripped = ln.strip()
        if stripped and not stripped.startswith("#") and "=" in stripped:
            k = stripped.split("=", 1)[0].strip()
            if k in drop_keys:
                continue
            if k in overrides:
                if k not in seen:
                    out_lines.append(f"{k}={overrides[k]}")
                    seen.add(k)
                continue
        out_lines.append(ln)
    for k, v in overrides.items():
        if k not in seen:
            out_lines.append(f"{k}={v}")
    prop_path.write_text("\n".join(out_lines) + "\n", encoding="utf-8", newline="\n")


rewrite_prop(sys_prop_path, sys_overrides, remove_keys)
rewrite_prop(prod_prop_path, prod_overrides, remove_keys)
PY

(
  cd "$aosp_root"
  PATH="$out_root/host/linux-x86/bin:$PATH" \
    "$build_image_bin" \
    "$work_dir/sys_root" \
    "$shared_sys_inter/prop" \
    "$work_dir/system_packaged.img" \
    "$work_dir/sys_root/system"
  PATH="$out_root/host/linux-x86/bin:$PATH" \
    "$build_image_bin" \
    "$work_dir/prod_root" \
    "$prod_inter/prop" \
    "$work_dir/product_packaged.img" \
    "$work_dir/sys_root/system"
)
system_img_source="$work_dir/system_packaged.img"
product_img_source="$work_dir/product_packaged.img"
echo "Built synchronized system.img + product.img (arm64_translation=$enable_arm64, bundle_sha256=$arm64_bundle_sha256)"

for entry in "${partition_images[@]}"; do
  IFS=: read -r part img max_mib <<<"$entry"
  src_part_img="$product_out/$img"
  if [[ "$img" == "system.img" ]]; then
    src_part_img="$system_img_source"
  elif [[ "$img" == "product.img" ]]; then
    src_part_img="$product_img_source"
  fi
  unsparse_image "$src_part_img" "$work_dir/$img.raw"
  sector="$(partition_start "$work_dir/os.img" "$part")"
  sz="$(stat -c %s "$work_dir/$img.raw")"
  (( sz <= max_mib * 1024 * 1024 )) || { echo "$img exceeds ${max_mib}M" >&2; exit 1; }
  dd if="$work_dir/$img.raw" of="$work_dir/os.img" bs=1M seek=$((sector / 2048)) conv=notrunc,sparse status=none
done

truncate -s 64M "$work_dir/metadata.img"
mkfs.ext4 -q -F -L metadata "$work_dir/metadata.img"

truncate -s 4280M "$work_dir/userdata.img"
sgdisk --zap-all \
  --new=1:2048:+4096M --typecode=1:8300 --change-name=1:userdata \
  --new=2:0:+64M --typecode=2:8300 --change-name=2:metadata \
  --new=3:0:+8M --typecode=3:8300 --change-name=3:misc \
  --new=4:0:+8M --typecode=4:8300 --change-name=4:frp \
  "$work_dir/userdata.img" >/dev/null
udata_sector="$(partition_start "$work_dir/userdata.img" 1)"
unsparse_image "$product_out/userdata.img" "$work_dir/userdata.raw"
dd if="$work_dir/userdata.raw" of="$work_dir/userdata.img" bs=1M seek=$((udata_sector / 2048)) conv=notrunc,sparse status=none

meta_sector="$(partition_start "$work_dir/userdata.img" 2)"
dd if="$work_dir/metadata.img" of="$work_dir/userdata.img" bs=1M seek=$((meta_sector / 2048)) conv=notrunc,sparse status=none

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
  for apk in WsaDexProbe WsaNativeProbe WsaWebViewProbe WsaAudioProbe WsaNotifyProbe WsaGmsProbe WsaMediaInputProbe WsaBenchX86_64; do
    src_apk="$product_out/system/app/$apk/$apk.apk"
    if [[ -f "$src_apk" ]]; then
      cp -- "$src_apk" "$output_dir/apks/$apk.apk"
    fi
  done

  zipalign_bin="$out_root/host/linux-x86/bin/zipalign"
  signapk_jar="$out_root/host/linux-x86/framework/signapk.jar"
  java_bin="$aosp_root/prebuilts/jdk/jdk21/linux-x86/bin/java"
  [[ -x "$java_bin" ]] || java_bin="$(command -v java || true)"
  plat_pem="$aosp_root/build/make/target/product/security/platform.x509.pem"
  plat_pk8="$aosp_root/build/make/target/product/security/platform.pk8"
  if [[ -n "${WSA_RELEASE_CERTIFICATE:-}" ]]; then
    rel_cert="$WSA_RELEASE_CERTIFICATE"
    [[ "$rel_cert" == /* ]] || rel_cert="$aosp_root/$rel_cert"
    if [[ -f "${rel_cert}.x509.pem" && -f "${rel_cert}.pk8" ]]; then
      plat_pem="${rel_cert}.x509.pem"
      plat_pk8="${rel_cert}.pk8"
    fi
  fi
  bench_jni_dir="$aosp_root/vendor/wsa/wsa-tests/bench/jni"
  clang_dir="$(ls -d "$aosp_root"/prebuilts/clang/host/linux-x86/clang-r* 2>/dev/null | sort -V | tail -n 1 || true)"
  bionic_arm64_lib="$aosp_root/prebuilts/runtime/mainline/runtime/sdk/android/arm64/lib"
  liblog_arm64_dir="$aosp_root/prebuilts/runtime/mainline/platform/sdk/android/arm64/lib"
  libz_arm64_dir="$(ls -d "$aosp_root"/prebuilts/vndk/v*/arm64/arch-arm64-armv8-a/shared/vndk-sp 2>/dev/null | sort -V | tail -n 1 || true)"
  ndk_inc="$out_root/soong/ndk/sysroot/usr/include"

  if [[ -f "$product_out/system/app/WsaBenchArm64Base/WsaBenchArm64Base.apk" && -d "$bench_jni_dir" ]]; then
    [[ -n "$clang_dir" && -x "$clang_dir/bin/clang++" && -d "$bionic_arm64_lib" && -x "$zipalign_bin" && -f "$signapk_jar" ]] || {
      echo "Missing AOSP Clang/ARM64 NDK prebuilts required to build pure-ARM64 test APKs" >&2
      exit 1
    }
    mkdir -p "$work_dir/arm64_libs"
    cxx="$clang_dir/bin/clang++"
    strip_bin="$clang_dir/bin/llvm-strip"
    libcxx_inc="$clang_dir/android_libc++/ndk/aarch64/include/c++/v1"
    libcxx_lib="$clang_dir/android_libc++/ndk/aarch64/lib"

    common_arm64_flags=(
      --target=aarch64-linux-android37
      -O3 -std=c++20 -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Wno-unused-parameter
      -DANDROID -DNDEBUG
      -nostdinc -nostdlib
      -isystem "$libcxx_inc"
      -isystem "$clang_dir/include/c++/v1"
      -isystem "$clang_dir/lib/clang/$(ls "$clang_dir/lib/clang" | head -n 1)/include"
      -isystem "$ndk_inc/aarch64-linux-android"
      -isystem "$ndk_inc"
      -I"$bench_jni_dir"
      -I"$aosp_root/libnativehelper/include_jni"
      -I"$aosp_root/external/vulkan-headers/include"
      -B"$bionic_arm64_lib"
      -L"$bionic_arm64_lib"
      -L"$liblog_arm64_dir"
      -L"$libz_arm64_dir"
      -L"$libcxx_lib"
      -Wl,-z,max-page-size=16384
      -Wl,--build-id=sha1
      -Wl,--no-undefined
    )
    rt_builtins="$("$cxx" --target=aarch64-linux-android37 -print-libgcc-file-name)"

    arm64_bench_so="$work_dir/arm64_libs/libwsa_bench_jni.so"
    "$cxx" "${common_arm64_flags[@]}" -shared -fPIC \
      "$bionic_arm64_lib/crtbegin_so.o" \
      "$bench_jni_dir/wsa_bench_jni.cpp" \
      "$libcxx_lib/libc++_static.a" "$libcxx_lib/libc++abi.a" "$rt_builtins" \
      -llog -lz -ldl -lm -lc \
      "$bionic_arm64_lib/crtend_so.o" \
      -o "$arm64_bench_so"
    "$strip_bin" --strip-unneeded "$arm64_bench_so"

    arm64_cli_so="$work_dir/arm64_libs/libwsa_arm64_cli_exec.so"
    "$cxx" "${common_arm64_flags[@]}" -fPIE -pie \
      "$bionic_arm64_lib/crtbegin_dynamic.o" \
      "$bench_jni_dir/wsa_arm64_cli_exec.cpp" \
      "$libcxx_lib/libc++_static.a" "$libcxx_lib/libc++abi.a" "$rt_builtins" \
      -ldl -lm -lc \
      "$bionic_arm64_lib/crtend_android.o" \
      -o "$arm64_cli_so"
    "$strip_bin" --strip-unneeded "$arm64_cli_so"

    assemble_pure_arm64_apk() {
      local base_name="$1"
      local out_name="$2"
      shift 2
      local base_apk="$product_out/system/app/$base_name/$base_name.apk"
      [[ -f "$base_apk" ]] || {
        echo "Missing base APK: $base_apk" >&2
        exit 1
      }

      python3 - "$base_apk" "$work_dir/${out_name}.unsigned.apk" "$@" <<'PY'
import struct
import sys
import zipfile
from pathlib import Path

base_apk = Path(sys.argv[1])
out_apk = Path(sys.argv[2])
so_paths = [Path(p) for p in sys.argv[3:] if p]

with zipfile.ZipFile(base_apk, "r") as zin, zipfile.ZipFile(out_apk, "w") as zout:
    for item in zin.infolist():
        fn = item.filename
        if fn.startswith("META-INF/") or fn.startswith("lib/"):
            continue
        data = zin.read(fn)
        zi = zipfile.ZipInfo(fn)
        zi.compress_type = item.compress_type
        zi.external_attr = item.external_attr
        zout.writestr(zi, data)

    for so in so_paths:
        raw = so.read_bytes()
        if len(raw) < 64 or raw[:4] != b"\x7fELF" or raw[4] != 2 or struct.unpack("<H", raw[18:20])[0] != 183:
            raise SystemExit(f"Refusing non-EM_AARCH64 binary in pure-ARM64 APK: {so}")
        zi = zipfile.ZipInfo(f"lib/arm64-v8a/{so.name}")
        zi.compress_type = zipfile.ZIP_STORED
        zi.external_attr = 0o100755 << 16
        zout.writestr(zi, raw)
PY
      "$zipalign_bin" -p -f 4 "$work_dir/${out_name}.unsigned.apk" "$work_dir/${out_name}.aligned.apk"
      "$java_bin" -Djava.library.path="$out_root/host/linux-x86/lib64" -jar "$signapk_jar" \
        "$plat_pem" "$plat_pk8" \
        "$work_dir/${out_name}.aligned.apk" "$output_dir/apks/${out_name}.apk"
    }

    assemble_pure_arm64_apk "WsaBenchArm64Base" "WsaBenchArm64" "$arm64_bench_so"
    assemble_pure_arm64_apk "WsaArm64ShowcaseBase" "WsaArm64Showcase" "$arm64_bench_so" "$arm64_cli_so"
  fi
fi

udata_meta_offset_bytes=$((meta_sector * 512))
udata_frp_sector="$(partition_start "$work_dir/userdata.img" 4)"
udata_frp_end_bytes=$(( (udata_frp_sector + 8 * 2048) * 512 ))
fingerprint="$(sed -n 's/^ro.system.build.fingerprint=//p' "$product_out/system/build.prop")"

cat > "$output_dir/manifest.txt" <<EOF
product=aosp_whp_x86_64
build_type=$build_type
fingerprint=$fingerprint
built_utc=$(date -u +%FT%TZ)
os_readonly=1
arm64_translation=$enable_arm64
arm64_translator_sha256=$arm64_bundle_sha256
kernel_sha256=$(sha256sum "$work_dir/initrd.img" >/dev/null && sha256sum "$product_out/kernel" | cut -d' ' -f1)
initrd_sha256=$(sha256sum "$work_dir/initrd.img" | cut -d' ' -f1)
system_sha256=$(sha256sum "$work_dir/system.img.raw" | cut -d' ' -f1)
vendor_sha256=$(sha256sum "$work_dir/vendor.img.raw" | cut -d' ' -f1)
os_img_sha256=$(sha256sum "$work_dir/os.img" | cut -d' ' -f1)
userdata_img_sha256=$(sha256sum "$work_dir/userdata.img" | cut -d' ' -f1)
metadata_offset_bytes=0
userdata_metadata_offset_bytes=$udata_meta_offset_bytes
userdata_persistent_end_bytes=$udata_frp_end_bytes
EOF

{
  printf '%s  kernel\n' "$(sha256sum "$product_out/kernel" | cut -d' ' -f1)"
  printf '%s  initrd.img\n' "$(sha256sum "$work_dir/initrd.img" | cut -d' ' -f1)"
  printf '%s  kernel-cmdline.txt\n' "$(sha256sum "$work_dir/kernel-cmdline.txt" | cut -d' ' -f1)"
  printf '%s  os.img\n' "$(sha256sum "$work_dir/os.img" | cut -d' ' -f1)"
  printf '%s  userdata.img\n' "$(sha256sum "$work_dir/userdata.img" | cut -d' ' -f1)"
  if [[ "$include_test_apks" == 1 ]]; then
    for apk in WsaDexProbe WsaNativeProbe WsaWebViewProbe WsaAudioProbe WsaNotifyProbe WsaGmsProbe WsaMediaInputProbe WsaBenchX86_64 WsaBenchArm64 WsaArm64Showcase; do
      if [[ -f "$output_dir/apks/$apk.apk" ]]; then
        printf '%s  apks/%s.apk\n' "$(sha256sum "$output_dir/apks/$apk.apk" | cut -d' ' -f1)" "$apk"
      fi
    done
  fi
} > "$output_dir/SHA256SUMS"

echo "DONE  WHP AOSP package ($build_type) ready in $output_dir"
cat "$output_dir/manifest.txt"
