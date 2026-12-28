#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage: AOSP_SOURCE_ROOT=/path/to/aosp stage-hyperv-gpu-driver.sh [--verify]

Stages the pinned Microsoft libdxg source and the current Intel Android DXG
driver from the Windows host into vendor/wsa for an E1 GPU-P build.
EOF
}

verify=0
if [[ $# -eq 1 && "$1" == --verify ]]; then
  verify=1
elif [[ $# -ne 0 ]]; then
  usage
  exit 2
fi

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
aosp_root="${AOSP_SOURCE_ROOT:-$HOME/aosp/src}"
target="$aosp_root/vendor/wsa/wsa_hyperv_x86_64/gpu-driver"
libdxg_commit="5c28ebb4ead460c23ec5e87decb7d1af7285bb59"
dxheaders_commit="364a2f4446b845e2046b3121a5d315e9e4e12f78"
source_cache="$HOME/.cache/wsa/gpu-userspace"
libdxg_manifest="$script_dir/wsa-libdxg-sources.sha256"
driver_manifest="$script_dir/wsa-intel-gpu-driver.sha256"
android_bp="$script_dir/wsa-gpu-driver.Android.bp"
compat="$script_dir/wsa-libdxg-android-compat.cpp"
expected_cab_sha256="a11c3191bab931b62fb44789f40e6ce977deb41d0539ca6e3f73a9a4fa6d3912"
expected_odm_sha256="1197322f1ad7698bfaa79e7b55b99044a3085fd526c63ce85ec5ddac1cb9aec2"

[[ -f "$aosp_root/build/envsetup.sh" ]] || {
  echo "AOSP source root is invalid: $aosp_root" >&2
  exit 1
}

normalize_manifest() {
  local manifest="$1"
  local normalized
  normalized="$(mktemp "${TMPDIR:-/tmp}/wsa-gpu-manifest.XXXXXX")"
  tr -d '\r' <"$manifest" >"$normalized"
  printf '%s\n' "$normalized"
}

verify_target() {
  [[ -d "$target" ]] || {
    echo "GPU-P staging directory is missing: $target" >&2
    return 1
  }
  local libdxg_norm driver_norm
  libdxg_norm="$(normalize_manifest "$libdxg_manifest")"
  driver_norm="$(normalize_manifest "$driver_manifest")"
  cmp -s "$android_bp" "$target/Android.bp"
  cmp -s "$compat" "$target/libdxg_compat.cpp"
  (
    cd "$target"
    sha256sum -c "$libdxg_norm"
    sha256sum -c "$driver_norm"
    grep -Fq "libdxg_commit=$libdxg_commit" gpu-driver.manifest.txt
    grep -Fq "directx_headers_commit=$dxheaders_commit" gpu-driver.manifest.txt
    grep -Fq "driver_cab_sha256=$expected_cab_sha256" gpu-driver.manifest.txt
    grep -Fq "odm_sha256=$expected_odm_sha256" gpu-driver.manifest.txt
  )
  rm -f -- "$libdxg_norm" "$driver_norm"
}

if [[ "$verify" == 1 ]]; then
  verify_target
  echo "GPU-P staged inputs verified"
  exit 0
fi

curl_args=(-fL --retry 3 --connect-timeout 30)
if [[ -n "${AOSP_PROXY:-}" ]]; then
  curl_args+=(--proxy "$AOSP_PROXY")
fi
mkdir -p "$source_cache"
normalized="$(normalize_manifest "$libdxg_manifest")"
while read -r expected relative; do
  [[ -n "$expected" && -n "$relative" ]] || continue
  case "$relative" in
    libdxg/*)
      commit="$libdxg_commit"
      repository="microsoft/libdxg"
      upstream="${relative#libdxg/}"
      ;;
    DirectX-Headers/*)
      commit="$dxheaders_commit"
      repository="microsoft/DirectX-Headers"
      upstream="${relative#DirectX-Headers/}"
      ;;
    *)
      echo "Unknown GPU userspace source path: $relative" >&2
      exit 1
      ;;
  esac
  cached="$source_cache/$relative"
  actual=""
  if [[ -f "$cached" ]]; then
    actual="$(sha256sum "$cached" | cut -d' ' -f1)"
  fi
  if [[ "$actual" != "$expected" ]]; then
    mkdir -p "$(dirname "$cached")"
    curl "${curl_args[@]}" \
      "https://raw.githubusercontent.com/$repository/$commit/$upstream" \
      -o "$cached.partial"
    [[ "$(sha256sum "$cached.partial" | cut -d' ' -f1)" == "$expected" ]] || {
      rm -f -- "$cached.partial"
      echo "Pinned GPU userspace source hash mismatch: $relative" >&2
      exit 1
    }
    mv -- "$cached.partial" "$cached"
  fi
done <"$normalized"
(
  cd "$source_cache"
  sha256sum -c "$normalized"
)
rm -f -- "$normalized"

cab="${WSA_GPU_DRIVER_CAB:-}"
if [[ -z "$cab" ]]; then
  cab="$(
    find /mnt/c/Windows/System32/DriverStore/FileRepository \
      -type f -name dxg_on_android.cab 2>/dev/null |
      sort -V | tail -n 1
  )"
fi
[[ -f "$cab" ]] || {
  echo "Intel dxg_on_android.cab is unavailable; set WSA_GPU_DRIVER_CAB" >&2
  exit 1
}
[[ "$(sha256sum "$cab" | cut -d' ' -f1)" == "$expected_cab_sha256" ]] || {
  echo "Intel GPU driver archive is not the pinned baseline" >&2
  exit 1
}

work="$(mktemp -d "${TMPDIR:-/tmp}/wsa-gpu-driver.XXXXXX")"
cab_work=""
cleanup() {
  if [[ -n "$cab_work" ]]; then
    rm -rf -- "$cab_work"
  fi
  rm -rf -- "$work"
}
trap cleanup EXIT
inner_cab="$cab"
if [[ "$(od -An -tx1 -N2 "$cab" | tr -d ' \n')" != 1f8b ]]; then
  cab_work="$(
    mktemp -d /mnt/c/ProgramData/WsaHyperV/.wsa-gpu-driver.XXXXXX
  )"
  /mnt/c/Windows/System32/expand.exe \
    "$(wslpath -w "$cab")" -F:* "$(wslpath -w "$cab_work")" >/dev/null
  inner_cab="$cab_work/dxg_on_android.cab"
  [[ -f "$inner_cab" ]] || {
    echo "Intel outer CAB did not contain dxg_on_android.cab" >&2
    exit 1
  }
fi
tar -xzf "$inner_cab" -C "$work" odm.img
[[ "$(sha256sum "$work/odm.img" | cut -d' ' -f1)" == "$expected_odm_sha256" ]] || {
  echo "Intel ODM image hash mismatch" >&2
  exit 1
}
debugfs_bin="$aosp_root/out/host/linux-x86/bin/debugfs"
if [[ ! -x "$debugfs_bin" ]]; then
  debugfs_bin="$(command -v debugfs || true)"
fi
[[ -n "$debugfs_bin" && -x "$debugfs_bin" ]] || {
  echo "debugfs is required to extract the pinned Intel ODM image" >&2
  exit 1
}

rm -rf -- "$target"
mkdir -p "$target/prebuilts/x86_64"
cp -a -- "$source_cache/libdxg" "$target/"
cp -a -- "$source_cache/DirectX-Headers" "$target/"
cp -- "$android_bp" "$target/Android.bp"
cp -- "$compat" "$target/libdxg_compat.cpp"
for file in \
    libigc.so \
    libigdgmm2A_64.so \
    libigdgmm64.so \
    libigdgmmstagingA_64.so \
    vulkan.nexus.so; do
  "$debugfs_bin" -R \
    "dump -p /lib64/$file $target/prebuilts/x86_64/$file" \
    "$work/odm.img" >/dev/null 2>&1
done

{
  echo "libdxg_commit=$libdxg_commit"
  echo "directx_headers_commit=$dxheaders_commit"
  echo "driver_cab_sha256=$expected_cab_sha256"
  echo "odm_sha256=$expected_odm_sha256"
} >"$target/gpu-driver.manifest.txt"
verify_target
echo "staged GPU-P driver inputs at $target"
