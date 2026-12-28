#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage: AOSP_SOURCE_ROOT=/path/to/aosp build-hyperv-aosp-kernel.sh

Builds the Android 6.18 GKI Hyper-V kernel and stages it at
vendor/wsa/wsa_hyperv_x86_64/kernel/kernel-6.18.

The kernel source is pinned to an upstream Git tree, not to the bytes of the
Gitiles archive: Gitiles regenerates archives with new file mtimes, so the
archive SHA-256 changes on every download while the content stays identical.

Optional environment:
  AOSP_PROXY              HTTP proxy for the one-time kernel source download
  WSA_KERNEL_ROOT         Android kernel source root
  WSA_KERNEL_ARCHIVE      Cached Gitiles source archive
  WSA_KERNEL_OUT          Out-of-tree kernel build directory
  WSA_KERNEL_STAGE_DIR    Where the kernel, config and manifest are staged
  WSA_KERNEL_JOBS         make parallelism (default: 8)
  WSA_LOG_DIR             Build log directory (default: ~/aosp/logs)
  WSA_LLVM_BIN            AOSP LLVM tool directory
  WSA_KERNEL_CLEAN        Set to 1 to recreate the kernel build directory
  WSA_DXGKRNL_CACHE       Pinned WSL dxgkrnl source cache directory
EOF
}

if [[ $# -ne 0 ]]; then
  usage
  exit 2
fi

aosp_root="${AOSP_SOURCE_ROOT:-$HOME/aosp/src}"
script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
kernel_root="${WSA_KERNEL_ROOT:-$HOME/aosp/kernel/common-android17-6.18}"
kernel_out="${WSA_KERNEL_OUT:-$HOME/aosp/kernel/out-hyperv-b2}"
archive="${WSA_KERNEL_ARCHIVE:-$HOME/aosp/kernel/common-android17-6.18-7db742ad9d16.tar.gz}"
revision="7db742ad9d16"
commit="7db742ad9d16a7d148b90d8d776f0dcf046bd2c0"
source_tree="362bfcc94bc96853b5beafcd85afc44628d2ac53"
dxg_source_tree="b7f9d1d871f30e5cfc286ac9e86444e1d415dbe7"
llvm_bin="${WSA_LLVM_BIN:-$aosp_root/prebuilts/clang/host/linux-x86/clang-r614150/bin}"
local_tools="$HOME/.local/share/wsa/kernel-build-tools"
libdw_root="$local_tools/libdw"
pahole_root="$local_tools/pahole"
pahole="$pahole_root/usr/bin/pahole"
aosp_lz4="$aosp_root/out/host/linux-x86/bin/lz4"
stage_dir="${WSA_KERNEL_STAGE_DIR:-$aosp_root/vendor/wsa/wsa_hyperv_x86_64/kernel}"
log_dir="${WSA_LOG_DIR:-$HOME/aosp/logs}"
localversion="-android17-5-g7db742ad9d16-ab16041044"
dxg_commit="973583ffa754d182305783311dfd0635c68f53a5"
dxg_cache="${WSA_DXGKRNL_CACHE:-$HOME/.cache/wsa/dxgkrnl-$dxg_commit}"
dxg_manifest="$script_dir/wsa-dxgkrnl-sources.sha256"
dxg_manifest_clean="$(mktemp "${TMPDIR:-/tmp}/wsa-dxgkrnl-manifest.XXXXXX")"
tr -d '\r' <"$dxg_manifest" >"$dxg_manifest_clean"

for path in "$aosp_root/build/envsetup.sh" "$llvm_bin/clang" "$llvm_bin/ld.lld" \
            "$aosp_lz4"; do
  [[ -e "$path" ]] || {
    echo "Required AOSP build input is missing: $path" >&2
    echo "Sync AOSP and build its host tools first (the A2 build); see docs/reproduce.md." >&2
    exit 1
  }
done

case "$kernel_out" in
  /|"$HOME"|"$aosp_root"|"$kernel_root")
    echo "Refusing unsafe kernel output path: $kernel_out" >&2
    exit 1
    ;;
esac

mkdir -p "$(dirname "$archive")" "$(dirname "$kernel_root")" "$log_dir" "$local_tools"

git_tree_of() {
  local work_tree="$1"
  local git_dir
  git_dir="$(mktemp -d "${TMPDIR:-/tmp}/wsa-kernel-tree.XXXXXX")"
  git init -q --bare "$git_dir"
  GIT_DIR="$git_dir" GIT_WORK_TREE="$work_tree" \
    git -c core.autocrlf=false -c core.fileMode=true -c core.symlinks=true \
    add -A -f -- .
  GIT_DIR="$git_dir" git write-tree
  rm -rf -- "$git_dir"
}

verify_source_tree() {
  local work_tree="$1"
  local actual
  actual="$(git_tree_of "$work_tree")"
  if [[ "$actual" != "$source_tree" ]]; then
    echo "Android kernel source does not match commit $commit" >&2
    echo "expected tree $source_tree, found $actual in $work_tree" >&2
    return 1
  fi
}

ensure_kernel_archive() {
  if [[ ! -f "$archive" ]]; then
    curl_args=(-fL --retry 3 --connect-timeout 30)
    if [[ -n "${AOSP_PROXY:-}" ]]; then
      curl_args+=(--proxy "$AOSP_PROXY")
    fi
    curl "${curl_args[@]}" \
      "https://android.googlesource.com/kernel/common/+archive/$revision.tar.gz" \
      -o "$archive.partial"
    mv -- "$archive.partial" "$archive"
  fi
}

extract_pristine_kernel() {
  local destination="$1"
  mkdir -p "$destination"
  tar -xzf "$archive" -C "$destination"
  verify_source_tree "$destination" || {
    echo "Delete $archive to download it again." >&2
    return 1
  }
}

recover_interrupted_dxg_injection() {
  local pristine actual
  actual="$(git_tree_of "$kernel_root")"
  if [[ "$actual" != "$dxg_source_tree" ]]; then
    echo "Android kernel source does not match the pinned pristine or WSA dxg tree" >&2
    echo "expected pristine $source_tree or interrupted E1 $dxg_source_tree, found $actual" >&2
    return 1
  fi
  ensure_kernel_archive
  pristine="$(mktemp -d "${TMPDIR:-/tmp}/wsa-kernel-pristine.XXXXXX")"
  extract_pristine_kernel "$pristine" || {
    rm -rf -- "$pristine"
    return 1
  }
  cp -- "$pristine/drivers/hv/Kconfig" "$kernel_root/drivers/hv/Kconfig"
  cp -- "$pristine/drivers/hv/Makefile" "$kernel_root/drivers/hv/Makefile"
  cp -- "$pristine/include/linux/hyperv.h" "$kernel_root/include/linux/hyperv.h"
  rm -rf -- "$kernel_root/drivers/hv/dxgkrnl"
  rm -f -- "$kernel_root/include/uapi/misc/d3dkmthk.h"
  rm -rf -- "$pristine"
  verify_source_tree "$kernel_root"
  echo "recovered interrupted dxgkrnl injection to pristine Android kernel source"
}

if [[ ! -f "$kernel_root/Makefile" ]]; then
  ensure_kernel_archive
  extract_dir="$kernel_root.partial"
  rm -rf -- "$extract_dir"
  mkdir -p "$extract_dir"
  extract_pristine_kernel "$extract_dir" || {
    rm -rf -- "$extract_dir"
    exit 1
  }
  rm -rf -- "$kernel_root"
  mv -- "$extract_dir" "$kernel_root"
else
  if ! verify_source_tree "$kernel_root"; then
    recover_interrupted_dxg_injection || exit 1
  fi
fi
echo "kernel source verified: commit $commit tree $source_tree"

[[ -f "$kernel_root/arch/x86/configs/gki_defconfig" ]] || {
  echo "Android kernel source is invalid: $kernel_root" >&2
  exit 1
}

curl_args=(-fL --retry 3 --connect-timeout 30)
if [[ -n "${AOSP_PROXY:-}" ]]; then
  curl_args+=(--proxy "$AOSP_PROXY")
fi
mkdir -p "$dxg_cache"
while read -r expected relative; do
  [[ -n "$expected" && -n "$relative" ]] || continue
  cached="$dxg_cache/$relative"
  actual=""
  if [[ -f "$cached" ]]; then
    actual="$(sha256sum "$cached" | cut -d' ' -f1)"
  fi
  if [[ "$actual" != "$expected" ]]; then
    mkdir -p "$(dirname "$cached")"
    curl "${curl_args[@]}" \
      "https://raw.githubusercontent.com/microsoft/WSL2-Linux-Kernel/$dxg_commit/$relative" \
      -o "$cached.partial"
    [[ "$(sha256sum "$cached.partial" | cut -d' ' -f1)" == "$expected" ]] || {
      rm -f -- "$cached.partial"
      echo "Pinned dxgkrnl source hash mismatch: $relative" >&2
      exit 1
    }
    mv -- "$cached.partial" "$cached"
  fi
done <"$dxg_manifest_clean"
(
  cd "$dxg_cache"
  sha256sum -c "$dxg_manifest_clean"
)
rm -f -- "$dxg_manifest_clean"

dxg_backup="$(mktemp -d "${TMPDIR:-/tmp}/wsa-dxgkrnl-backup.XXXXXX")"
dxg_applied=0
restore_dxgkrnl() {
  [[ "$dxg_applied" == 1 ]] || return 0
  cp -- "$dxg_backup/hv-Kconfig" "$kernel_root/drivers/hv/Kconfig"
  cp -- "$dxg_backup/hv-Makefile" "$kernel_root/drivers/hv/Makefile"
  cp -- "$dxg_backup/linux-hyperv.h" "$kernel_root/include/linux/hyperv.h"
  rm -rf -- "$kernel_root/drivers/hv/dxgkrnl"
  rm -f -- "$kernel_root/include/uapi/misc/d3dkmthk.h"
  rm -rf -- "$dxg_backup"
  dxg_applied=0
  verify_source_tree "$kernel_root" || exit 1
}
trap restore_dxgkrnl EXIT

[[ ! -e "$kernel_root/drivers/hv/dxgkrnl" ]] || {
  echo "Android kernel source unexpectedly contains dxgkrnl" >&2
  exit 1
}
[[ ! -e "$kernel_root/include/uapi/misc/d3dkmthk.h" ]] || {
  echo "Android kernel source unexpectedly contains d3dkmthk.h" >&2
  exit 1
}
cp -- "$kernel_root/drivers/hv/Kconfig" "$dxg_backup/hv-Kconfig"
cp -- "$kernel_root/drivers/hv/Makefile" "$dxg_backup/hv-Makefile"
cp -- "$kernel_root/include/linux/hyperv.h" "$dxg_backup/linux-hyperv.h"
cp -a -- "$dxg_cache/drivers/hv/dxgkrnl" "$kernel_root/drivers/hv/"
cp -- "$dxg_cache/include/uapi/misc/d3dkmthk.h" \
  "$kernel_root/include/uapi/misc/d3dkmthk.h"
dxg_applied=1

python3 - "$kernel_root/drivers/hv/Kconfig" \
  "$kernel_root/drivers/hv/Makefile" \
  "$kernel_root/include/linux/hyperv.h" <<'PY'
from pathlib import Path
import sys

kconfig = Path(sys.argv[1])
makefile = Path(sys.argv[2])
hyperv = Path(sys.argv[3])

text = kconfig.read_text()
marker = '\nendmenu\n'
if marker not in text:
    raise SystemExit("could not locate Hyper-V Kconfig menu end")
kconfig.write_text(
    text.replace(
        marker,
        '\nsource "drivers/hv/dxgkrnl/Kconfig"\n\nendmenu\n',
        1,
    )
)

text = makefile.read_text()
marker = 'obj-$(CONFIG_MSHV_ROOT)'
lines = text.splitlines()
index = next((i for i, line in enumerate(lines) if marker in line), -1)
if index < 0:
    raise SystemExit("could not locate Hyper-V Makefile insertion point")
lines.insert(index + 1, 'obj-$(CONFIG_DXGKRNL)\t\t+= dxgkrnl/')
makefile.write_text('\n'.join(lines) + '\n')

text = hyperv.read_text()
marker = '/*\n * Synthetic FC GUID'
if marker not in text:
    raise SystemExit("could not locate Hyper-V GUID insertion point")
guids = '''/*
 * GPU paravirtualization global DXGK channel
 * {DDE9CBC0-5060-4436-9448-EA1254A5D177}
 */
#define HV_GPUP_DXGK_GLOBAL_GUID \\
\t.guid = GUID_INIT(0xdde9cbc0, 0x5060, 0x4436, 0x94, 0x48, \\
\t\t\t  0xea, 0x12, 0x54, 0xa5, 0xd1, 0x77)

/*
 * GPU paravirtualization per virtual GPU DXGK channel
 * {6E382D18-3336-4F4B-ACC4-2B7703D4DF4A}
 */
#define HV_GPUP_DXGK_VGPU_GUID \\
\t.guid = GUID_INIT(0x6e382d18, 0x3336, 0x4f4b, 0xac, 0xc4, \\
\t\t\t  0x2b, 0x77, 0x3, 0xd4, 0xdf, 0x4a)

'''
hyperv.write_text(text.replace(marker, guids + marker, 1))
PY

echo "dxgkrnl source staged: WSL commit $dxg_commit"

if [[ ! -f /usr/include/dwarf.h && ! -f "$libdw_root/usr/include/dwarf.h" ]]; then
  mkdir -p "$libdw_root/debs" "$libdw_root/usr"
  (
    cd "$libdw_root/debs"
    apt-get download libdw-dev libdw1t64
  )
  find "$libdw_root/debs" -maxdepth 1 -type f -name '*.deb' \
    -exec dpkg-deb -x {} "$libdw_root" \;
fi

if [[ -f /usr/include/dwarf.h ]]; then
  cpath="${CPATH:-}"
  library_path="${LIBRARY_PATH:-}"
  ld_library_path="${LD_LIBRARY_PATH:-}"
else
  [[ -f "$libdw_root/usr/include/dwarf.h" ]] || {
    echo "libdw development headers are unavailable" >&2
    exit 1
  }
  cpath="$libdw_root/usr/include${CPATH:+:$CPATH}"
  library_path="$libdw_root/usr/lib/x86_64-linux-gnu${LIBRARY_PATH:+:$LIBRARY_PATH}"
  ld_library_path="$libdw_root/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi

if [[ ! -x "$pahole" ]]; then
  mkdir -p "$pahole_root/debs"
  (
    cd "$pahole_root/debs"
    apt-get download pahole libdwarves1 libbpf1
  )
  find "$pahole_root/debs" -maxdepth 1 -type f -name '*.deb' \
    -exec dpkg-deb -x {} "$pahole_root" \;
fi
[[ -x "$pahole" ]] || {
  echo "pahole is unavailable for Android BTF generation" >&2
  exit 1
}

pahole_lib="$pahole_root/usr/lib/x86_64-linux-gnu"
library_path="$pahole_lib${library_path:+:$library_path}"
ld_library_path="$pahole_lib${ld_library_path:+:$ld_library_path}"

if [[ "${WSA_KERNEL_CLEAN:-0}" == 1 ]]; then
  rm -rf -- "$kernel_out"
fi
mkdir -p "$kernel_out" "$stage_dir"

make_args=(
  -C "$kernel_root"
  "O=$kernel_out"
  ARCH=x86_64
  "LLVM=$llvm_bin/"
  "PAHOLE=$pahole"
  HOSTCFLAGS=-Wno-error=unused-but-set-global
  "LZ4=$aosp_lz4"
)

env CPATH="$cpath" LIBRARY_PATH="$library_path" \
  LD_LIBRARY_PATH="$ld_library_path" \
  make "${make_args[@]}" gki_defconfig \
  >"$log_dir/b2-kernel-config.log"

"$kernel_root/scripts/config" --file "$kernel_out/.config" \
  --disable RUST \
  --disable ANDROID_BINDER_IPC_RUST \
  --disable MODULE_SIG_FORCE \
  --enable HYPERV \
  --enable HYPERV_VMBUS \
  --enable PCI_HYPERV \
  --enable HYPERV_STORAGE \
  --enable HYPERV_NET \
  --enable HYPERV_VSOCKETS \
  --enable DXGKRNL \
  --enable DMABUF_HEAPS_SYSTEM \
  --enable HID_HYPERV_MOUSE \
  --enable HYPERV_KEYBOARD \
  --enable DRM_VKMS \
  --enable DEBUG_INFO_BTF \
  --enable MODULE_ALLOW_BTF_MISMATCH \
  --disable DRM_HYPERV \
  --disable FB_HYPERV \
  --disable VIRTIO_PCI \
  --disable VIRTIO_MMIO \
  --set-str LOCALVERSION "$localversion" \
  --disable LOCALVERSION_AUTO

env CPATH="$cpath" LIBRARY_PATH="$library_path" \
  LD_LIBRARY_PATH="$ld_library_path" \
  make "${make_args[@]}" olddefconfig \
  >>"$log_dir/b2-kernel-config.log"

required_configs=(
  EFI_STUB
  HYPERV
  HYPERV_VMBUS
  PCI_HYPERV
  HYPERV_STORAGE
  HYPERV_NET
  HYPERV_VSOCKETS
  DXGKRNL
  DMABUF_HEAPS_SYSTEM
  HID_HYPERV_MOUSE
  HYPERV_KEYBOARD
  DRM_VKMS
  DEBUG_INFO_BTF
  MODULE_ALLOW_BTF_MISMATCH
  ANDROID_BINDER_IPC
  SECURITY_SELINUX
  DM_VERITY
  EROFS_FS
  F2FS_FS
  SERIAL_8250_CONSOLE
)
for required in "${required_configs[@]}"; do
  grep -qx "CONFIG_$required=y" "$kernel_out/.config" || {
    echo "Required Hyper-V AOSP kernel config is unavailable: $required" >&2
    exit 1
  }
done

env CPATH="$cpath" LIBRARY_PATH="$library_path" \
  LD_LIBRARY_PATH="$ld_library_path" \
  make "${make_args[@]}" -j"${WSA_KERNEL_JOBS:-8}" bzImage \
  2>&1 | tee "$log_dir/b2-kernel-build.log"

release="$(cat "$kernel_out/include/config/kernel.release")"
[[ "$release" == "6.18.32$localversion" ]] || {
  echo "Unexpected kernel release: $release" >&2
  exit 1
}

grep -q " t storvsc_probe" "$kernel_out/System.map" ||
  { echo "StorVSC is not built into the kernel" >&2; exit 1; }
grep -q " t netvsc_probe" "$kernel_out/System.map" ||
  { echo "NetVSC is not built into the kernel" >&2; exit 1; }
grep -q " t hv_pci_probe" "$kernel_out/System.map" ||
  { echo "Hyper-V PCI frontend is not built into the kernel" >&2; exit 1; }
grep -q "__initcall__kmod_hv_sock" "$kernel_out/System.map" ||
  { echo "Hyper-V Socket is not built into the kernel" >&2; exit 1; }
grep -q " d vkms_driver" "$kernel_out/System.map" ||
  { echo "VKMS is not built into the kernel" >&2; exit 1; }
grep -q " t dxgk_open" "$kernel_out/System.map" ||
  { echo "dxgkrnl is not built into the kernel" >&2; exit 1; }
readelf -S "$kernel_out/vmlinux" | grep '\.BTF' >/dev/null ||
  { echo "The Android kernel BTF section is missing" >&2; exit 1; }

cp -- "$kernel_out/arch/x86/boot/bzImage" "$stage_dir/kernel-6.18"
cp -- "$kernel_out/.config" "$stage_dir/kernel-config.txt"
cp -- "$kernel_out/System.map" "$stage_dir/System.map"
{
  echo "revision=$revision"
  echo "commit=$commit"
  echo "source_tree=$source_tree"
  echo "dxgkrnl_commit=$dxg_commit"
  echo "dxgkrnl_manifest_sha256=$(sha256sum "$dxg_manifest" | cut -d' ' -f1)"
  echo "kernel_release=$release"
  echo "kernel_sha256=$(sha256sum "$stage_dir/kernel-6.18" | cut -d' ' -f1)"
  echo "llvm=$("$llvm_bin/clang" --version | head -n 1)"
  echo "pahole=$(env LD_LIBRARY_PATH="$ld_library_path" "$pahole" --version 2>&1 | head -n 1)"
} >"$stage_dir/manifest.txt"

restore_dxgkrnl
file "$stage_dir/kernel-6.18"
cat "$stage_dir/manifest.txt"
