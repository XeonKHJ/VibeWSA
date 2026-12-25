#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage: AOSP_SOURCE_ROOT=/path/to/aosp build-hyperv-aosp-kernel.sh

Builds the Android 6.18 GKI Hyper-V kernel and stages it at
vendor/wsa/wsa_hyperv_x86_64/kernel/kernel-6.18.

Optional environment:
  AOSP_PROXY              HTTP proxy for the one-time kernel source download
  WSA_KERNEL_ROOT         Android kernel source root
  WSA_KERNEL_OUT          Out-of-tree kernel build directory
  WSA_LLVM_BIN            AOSP LLVM tool directory
  WSA_KERNEL_CLEAN        Set to 1 to recreate the kernel build directory
EOF
}

if [[ $# -ne 0 ]]; then
  usage
  exit 2
fi

aosp_root="${AOSP_SOURCE_ROOT:-$HOME/aosp/src}"
kernel_root="${WSA_KERNEL_ROOT:-$HOME/aosp/kernel/common-android17-6.18}"
kernel_out="${WSA_KERNEL_OUT:-$HOME/aosp/kernel/out-hyperv-b2}"
archive_root="$HOME/aosp/kernel"
archive="$archive_root/common-android17-6.18-7db742ad9d16.tar.gz"
revision="7db742ad9d16"
archive_sha256="e558e6ff104316f15b6674395b037f4c0e85c79e49bd53ed2fa6277069828dab"
llvm_bin="${WSA_LLVM_BIN:-$aosp_root/prebuilts/clang/host/linux-x86/clang-r614150/bin}"
local_tools="$HOME/.local/share/wsa/kernel-build-tools"
libdw_root="$local_tools/libdw"
pahole_root="$local_tools/pahole"
pahole="$pahole_root/usr/bin/pahole"
aosp_lz4="$aosp_root/out/host/linux-x86/bin/lz4"
stage_dir="$aosp_root/vendor/wsa/wsa_hyperv_x86_64/kernel"
log_dir="$HOME/aosp/logs"
localversion="-android17-5-g7db742ad9d16-ab16041044"

for path in "$aosp_root/build/envsetup.sh" "$llvm_bin/clang" "$llvm_bin/ld.lld" \
            "$aosp_lz4"; do
  [[ -e "$path" ]] || {
    echo "Required AOSP build input is missing: $path" >&2
    exit 1
  }
done

case "$kernel_out" in
  /|"$HOME"|"$aosp_root"|"$kernel_root")
    echo "Refusing unsafe kernel output path: $kernel_out" >&2
    exit 1
    ;;
esac

mkdir -p "$archive_root" "$log_dir" "$local_tools"

if [[ ! -f "$kernel_root/Makefile" ]]; then
  if [[ ! -f "$archive" ]]; then
    curl_args=(-fL --retry 3 --connect-timeout 30)
    if [[ -n "${AOSP_PROXY:-}" ]]; then
      curl_args+=(--proxy "$AOSP_PROXY")
    fi
    curl "${curl_args[@]}" \
      "https://android.googlesource.com/kernel/common/+archive/$revision.tar.gz" \
      -o "$archive"
  fi
  echo "$archive_sha256  $archive" | sha256sum -c -
  mkdir -p "$kernel_root"
  tar -xzf "$archive" -C "$kernel_root"
fi

[[ -f "$kernel_root/arch/x86/configs/gki_defconfig" ]] || {
  echo "Android kernel source is invalid: $kernel_root" >&2
  exit 1
}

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
  --enable HYPERV_STORAGE \
  --enable HYPERV_NET \
  --enable HYPERV_VSOCKETS \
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
  HYPERV_STORAGE
  HYPERV_NET
  HYPERV_VSOCKETS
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
grep -q "__initcall__kmod_hv_sock" "$kernel_out/System.map" ||
  { echo "Hyper-V Socket is not built into the kernel" >&2; exit 1; }
grep -q " d vkms_driver" "$kernel_out/System.map" ||
  { echo "VKMS is not built into the kernel" >&2; exit 1; }
readelf -S "$kernel_out/vmlinux" | grep -q '\.BTF' ||
  { echo "The Android kernel BTF section is missing" >&2; exit 1; }

cp -- "$kernel_out/arch/x86/boot/bzImage" "$stage_dir/kernel-6.18"
cp -- "$kernel_out/.config" "$stage_dir/kernel-config.txt"
cp -- "$kernel_out/System.map" "$stage_dir/System.map"
{
  echo "revision=$revision"
  echo "archive_sha256=$archive_sha256"
  echo "kernel_release=$release"
  echo "kernel_sha256=$(sha256sum "$stage_dir/kernel-6.18" | cut -d' ' -f1)"
  echo "llvm=$("$llvm_bin/clang" --version | head -n 1)"
  echo "pahole=$(env LD_LIBRARY_PATH="$ld_library_path" "$pahole" --version 2>&1 | head -n 1)"
} >"$stage_dir/manifest.txt"

file "$stage_dir/kernel-6.18"
cat "$stage_dir/manifest.txt"
