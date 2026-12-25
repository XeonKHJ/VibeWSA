#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage: AOSP_SOURCE_ROOT=/path/to/aosp launch-aosp-cuttlefish.sh [cvd create/start arguments...]

Required local inputs:
  - AOSP aosp_cf_x86_64_only_phone host and product artifacts
  - extracted cuttlefish-base 1.60.2 under WSA_CUTTLEFISH_PACKAGE_ROOT

Optional environment:
  WSA_CUTTLEFISH_PACKAGE_ROOT  extracted Debian package root
  WSA_CVD_GROUP_NAME           CVD group to create or start (default: cvd_1)
  WSA_CVD_CPUS                 guest CPUs (default: 4)
  WSA_CVD_MEMORY_MB            guest RAM in MiB (default: 4096)
  WSA_CVD_DISPLAY0             primary display specification
  WSA_CVD_DISPLAY1             secondary display specification
EOF
}

die() {
  echo "ERROR: $*" >&2
  exit 1
}

if [[ $# -eq 1 && ( "$1" == "-h" || "$1" == "--help" ) ]]; then
  usage
  exit 0
fi

aosp_root="${AOSP_SOURCE_ROOT:-$HOME/aosp/src}"
package_root="${WSA_CUTTLEFISH_PACKAGE_ROOT:-$HOME/.local/share/wsa/cuttlefish-host-1.60.2}"
group_name="${WSA_CVD_GROUP_NAME:-cvd_1}"
product_out="$aosp_root/out/target/product/vsoc_x86_64_only"
aosp_host_out="$aosp_root/out/host/linux-x86"
host_tools="$package_root/host-tools"
package_files="$package_root/root/usr/lib/cuttlefish-common/bin"
cvd_bin="$package_root/root/usr/bin/cvd"
preload="$package_root/wsa-container-marker.so"
script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
marker_source="$script_dir/wsa-container-marker.c"

cpus="${WSA_CVD_CPUS:-4}"
memory_mb="${WSA_CVD_MEMORY_MB:-4096}"
display0="${WSA_CVD_DISPLAY0:-width=720,height=1280,dpi=320,refresh_rate_hz=60}"
display1="${WSA_CVD_DISPLAY1:-width=960,height=720,dpi=240,refresh_rate_hz=60}"

[[ "$package_root" != "/" && "$package_root" != "$HOME" ]] ||
  die "WSA_CUTTLEFISH_PACKAGE_ROOT must name an extracted package directory, not / or \$HOME"
[[ "$group_name" =~ ^[A-Za-z0-9_.-]+$ ]] ||
  die "WSA_CVD_GROUP_NAME contains unsupported characters: $group_name"
[[ "$cpus" =~ ^[1-9][0-9]*$ ]] ||
  die "WSA_CVD_CPUS must be a positive integer"
[[ "$memory_mb" =~ ^[1-9][0-9]*$ ]] ||
  die "WSA_CVD_MEMORY_MB must be a positive integer"

[[ -d "$package_root/root" ]] ||
  die "cuttlefish-base 1.60.2 is not extracted at $package_root; expected $package_root/root"
[[ -x "$cvd_bin" ]] ||
  die "official CVD binary is missing or not executable: $cvd_bin"
[[ -f "$marker_source" ]] ||
  die "WSL preload source is missing: $marker_source"

for image in system.img vendor.img boot.img userdata.img; do
  [[ -f "$product_out/$image" ]] ||
    die "AOSP product artifact is missing: $product_out/$image"
done

for binary in run_cvd assemble_cvd crosvm; do
  [[ -x "$aosp_host_out/bin/$binary" ]] ||
    die "AOSP host artifact is missing or not executable: $aosp_host_out/bin/$binary"
done

package_binaries=(
  cf_vhost_user_input
  adb_connector
  cvd_import_locations
  console_forwarder
  casimir_control_server
  tcp_connector
)

for binary in "${package_binaries[@]}"; do
  [[ -x "$package_files/$binary" ]] ||
    die "cuttlefish-base package artifact is missing or not executable: $package_files/$binary"
done

if [[ ! -e /dev/kvm || ! -r /dev/kvm || ! -w /dev/kvm ]]; then
  die "KVM is unavailable: /dev/kvm must be readable and writable"
fi

mkdir -p -- "$package_root" /var/tmp/cvd/lock ||
  die "cannot create Cuttlefish package or lock directories"

if [[ -L /var/tmp/cvd/lock/local-instance-1.lock ]]; then
  die "refusing to use a symlink as /var/tmp/cvd/lock/local-instance-1.lock"
fi
if [[ -e /var/tmp/cvd/lock/local-instance-1.lock &&
      ! -f /var/tmp/cvd/lock/local-instance-1.lock ]]; then
  die "/var/tmp/cvd/lock/local-instance-1.lock is not a regular file"
fi

chmod 1777 /var/tmp/cvd 2>/dev/null ||
  [[ -w /var/tmp/cvd ]] ||
  die "/var/tmp/cvd is not writable; run the system Cuttlefish lock setup first"
chmod 0755 /var/tmp/cvd/lock 2>/dev/null ||
  [[ -w /var/tmp/cvd/lock ]] ||
  die "/var/tmp/cvd/lock is not writable; run the system Cuttlefish lock setup first"
: > /var/tmp/cvd/lock/local-instance-1.lock ||
  die "cannot create /var/tmp/cvd/lock/local-instance-1.lock"
chmod 0666 /var/tmp/cvd/lock/local-instance-1.lock 2>/dev/null ||
  [[ -w /var/tmp/cvd/lock/local-instance-1.lock ]] ||
  die "/var/tmp/cvd/lock/local-instance-1.lock is not writable"

command -v "${CC:-cc}" >/dev/null 2>&1 ||
  die "C compiler is required to build the WSL preload shim: ${CC:-cc}"

preload_tmp="$(mktemp "$package_root/.wsa-container-marker.XXXXXX.so")"
staging_overlay=""
cleanup() {
  rm -f -- "$preload_tmp"
  if [[ -n "$staging_overlay" ]]; then
    rm -rf -- "$staging_overlay"
  fi
}
trap cleanup EXIT

"${CC:-cc}" -shared -fPIC -O2 -Wall -Wextra \
  -o "$preload_tmp" "$marker_source" -ldl ||
  die "failed to build the WSL Cuttlefish preload shim"
mv -f -- "$preload_tmp" "$preload"
preload_tmp=""

staging_overlay="$(mktemp -d "$package_root/.host-tools.XXXXXX")"
cp -as -- "$aosp_host_out/." "$staging_overlay/" ||
  die "failed to stage AOSP Cuttlefish host artifacts"
rm -f -- "$staging_overlay/etc/debian_substitution_marker"
for binary in "${package_binaries[@]}"; do
  rm -f -- "$staging_overlay/bin/$binary"
  ln -s -- "$package_files/$binary" "$staging_overlay/bin/$binary"
done

case "$host_tools" in
  "$package_root"/host-tools) ;;
  *) die "refusing to replace an unexpected host-tools path: $host_tools" ;;
esac
rm -rf -- "$host_tools"
mv -- "$staging_overlay" "$host_tools"
staging_overlay=""

export ANDROID_HOST_OUT="$host_tools"
export ANDROID_PRODUCT_OUT="$product_out"
export WSA_ALLOW_AOSP_CUTTLEFISH_HOST=1
export LD_PRELOAD="$preload${LD_PRELOAD:+:$LD_PRELOAD}"
export PATH="$host_tools/bin:$PATH"

launch_args=(
  "--num_instances=1"
  "--base_instance_num=1"
  "--cpus=$cpus"
  "--memory_mb=$memory_mb"
  "--vm_manager=crosvm"
  "--gpu_mode=guest_swiftshader"
  "--hwcomposer=ranchu"
  "--enable_tap_devices=false"
  "--enable_wifi=false"
  "--enable_host_bluetooth=false"
  "--enable_host_nfc=false"
  "--enable_host_uwb=false"
  "--enable_modem_simulator=false"
  "--enable_audio=false"
  "--enable_bootanimation=false"
  "--display0=$display0"
  "--display1=$display1"
)

work_dir="$(mktemp -d "$package_root/.cvd-launch.XXXXXX")"
rm -f -- "$preload_tmp"
cleanup() {
  rm -f -- "$preload_tmp"
  if [[ -n "$staging_overlay" ]]; then
    rm -rf -- "$staging_overlay"
  fi
  rm -rf -- "$work_dir"
}
fleet_json="$work_dir/fleet.json"
fleet_log="$work_dir/fleet.log"

if ! "$cvd_bin" fleet >"$fleet_json" 2>"$fleet_log"; then
  cat "$fleet_log" >&2
  die "official CVD could not inspect the current fleet"
fi

command -v python3 >/dev/null 2>&1 ||
  die "python3 is required to inspect the CVD fleet result"

group_state="$(
  python3 - "$fleet_json" "$group_name" <<'PY'
import json
import sys

with open(sys.argv[1], encoding="utf-8") as stream:
    fleet = json.load(stream)

for group in fleet.get("groups", []):
    if group.get("group_name") != sys.argv[2]:
        continue
    statuses = {
        instance.get("status", "")
        for instance in group.get("instances", [])
    }
    if statuses == {"Running"}:
        print("Running")
    elif "Running" in statuses:
        print("Partial")
    elif statuses:
        print(",".join(sorted(statuses)))
    else:
        print("Empty")
    raise SystemExit

print("Missing")
PY
)"

case "$group_state" in
  Running)
    echo "Cuttlefish group $group_name is already running; no create/start action was needed."
    "$cvd_bin" --group_name="$group_name" status
    exit 0
    ;;
  Missing)
    echo "Creating Cuttlefish group $group_name with the AOSP/package mixed host tools..."
    "$cvd_bin" create \
      --group_name="$group_name" \
      --host_path="$host_tools" \
      --product_path="$product_out" \
      --nostart \
      --print_group_format=json \
      "${launch_args[@]}" \
      "$@"
    ;;
  Stopped)
    echo "Starting existing stopped Cuttlefish group $group_name..."
    ;;
  *)
    die "Cuttlefish group $group_name is in state '$group_state'; stop or remove it before relaunching"
    ;;
esac

"$cvd_bin" --group_name="$group_name" start \
  --daemon=true \
  "${launch_args[@]}" \
  "$@"

echo "Cuttlefish group $group_name started."
