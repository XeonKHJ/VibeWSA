#!/usr/bin/env bash
set -euo pipefail

if [[ $# -gt 1 || $# -eq 1 && "$1" == "-h" ]]; then
  echo "usage: AOSP_SOURCE_ROOT=/path/to/aosp $0" >&2
  exit 2
fi

project_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
script_dir="$project_root/tools"
aosp_root="${AOSP_SOURCE_ROOT:-${1:-/home/$USER/aosp/src}}"
source_root="$project_root/aosp-overlays"
target_root="$aosp_root/vendor/wsa"

if [[ ! -f "$aosp_root/build/envsetup.sh" ]]; then
  echo "AOSP source root is invalid: $aosp_root" >&2
  exit 1
fi

mkdir -p "$target_root"
# --no-times makes changed files newer than any output produced from the previous
# staged content, including edits made while another build is still running.
rsync -a --checksum --no-times --delete \
  --exclude='wsa-runtime/' \
  --exclude='wsa_hyperv_x86_64/kernel/' \
  "$source_root/" "$target_root/"

# Recover from an in-flight build that produced stale output after the source
# had been copied with an older preserved timestamp.
if [[ "${WSA_OVERLAY_FORCE_MTIME:-0}" == "1" ]]; then
  find "$target_root" -type f \
    ! -path "$target_root/wsa_hyperv_x86_64/kernel/*" \
    -exec touch {} +
fi

microdroid_overlay="$source_root/wsa-runtime/microdroid-exit"
microdroid_source="$aosp_root/packages/modules/Virtualization/tests/testapk/src/native/exitbinary.cpp"
microdroid_target_root="$aosp_root/packages/modules/Virtualization/wsa_microdroid_exit"
microdroid_target="$microdroid_target_root/src/native/exitbinary.cpp"
if [[ ! -f "$microdroid_source" ]]; then
  echo "missing AOSP Microdroid exit source: $microdroid_source" >&2
  exit 1
fi
rsync -a --checksum --no-times --delete \
    "$microdroid_overlay/" "$microdroid_target_root/"
mkdir -p "$(dirname "$microdroid_target")"
cp "$microdroid_source" "$microdroid_target"

gpu_driver_target="$target_root/wsa_hyperv_x86_64/gpu-driver"
if [[ "${WSA_GPU_P:-0}" == 1 || "${WSA_GPU_P:-0}" == true ]]; then
  AOSP_SOURCE_ROOT="$aosp_root" \
    bash "$script_dir/stage-hyperv-gpu-driver.sh"
else
  rm -rf -- "$gpu_driver_target"
fi

echo "staged AOSP overlays at $target_root"
