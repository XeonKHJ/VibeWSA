#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage: AOSP_SOURCE_ROOT=/path/to/aosp audit-whp-release.sh

Audits a built aosp_whp_x86_64 user image before WHP packaging.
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
installed="$product_out/installed-files.txt"
feature_xml="$product_out/vendor/etc/permissions/wsa_excluded_hardware.xml"
system_prop="$product_out/system/build.prop"

for required in "$installed" "$feature_xml" "$system_prop"; do
  [[ -f "$required" ]] || {
    echo "Release audit artifact is missing: $required" >&2
    exit 1
  }
done
installed_files=("$installed")
for partition_list in "$product_out"/installed-files-*.txt; do
  [[ -f "$partition_list" ]] && installed_files+=("$partition_list")
done

fail() {
  echo "FAIL  $1" >&2
  exit 1
}
pass() {
  echo "PASS  $1"
}

build_type="$(sed -n 's/^ro.build.type=//p' "$system_prop")"
[[ "$build_type" == user ]] || fail "ro.build.type=$build_type; expected user"
pass "ro.build.type=user"

debuggable="$(sed -n 's/^ro.debuggable=//p' "$system_prop")"
[[ "${debuggable:-0}" == 0 ]] || fail "ro.debuggable=${debuggable:-missing}; expected 0"
pass "ro.debuggable=0"

secure="$(sed -n 's/^ro.secure=//p' "$system_prop")"
[[ "${secure:-1}" == 1 ]] || fail "ro.secure=${secure:-missing}; expected 1"
build_tags="$(sed -n 's/^ro.build.tags=//p' "$system_prop")"
case "$build_tags" in
  dev-keys|release-keys) ;;
  *) fail "ro.build.tags=$build_tags; expected custom/release signing, not test-keys" ;;
esac
pass "ro.secure=1 and non-test signing tags ($build_tags)"

properties="$(
  find "$product_out/system" "$product_out/product" "$product_out/vendor" \
    -type f \( -name '*.prop' -o -name '*.rc' \) -print0 |
    xargs -0 grep -HnE \
      'persist\.adb\.tcp\.port|ro\.adb\.secure=0|service\.adb\.listen_addrs|set_adb' \
      || true
)"
[[ -z "$properties" ]] ||
  fail "release debug entry remains in generated properties/init files: $properties"
pass "no generated TCP ADB/debug activation property"

forbidden_files="$(
  grep -Ei \
    '(/system/apex/com\.android\.adbd\.apex|/system/bin/adbd$|/system/bin/set_adb$|/system/app/(Traceur|Camera2|DeviceDiagnostics|SecureElement)/|/system/priv-app/(TeleService|TelephonyProvider|MmsService|DeviceAsWebcam)/|/vendor/(apex|bin|lib64)/.*(emulated\.camera|fingerprint|(^|[^a-z])npu([^a-z]|$)|sensor|wifi|rild))' \
    "${installed_files[@]}" || true
)"
[[ -z "$forbidden_files" ]] ||
  fail "unsupported/debug components remain in the user image: $forbidden_files"
pass "forbidden ADB, Cuttlefish HAL and telephony/emulated-camera packages are absent"

required_features=(
  android.hardware.audio.output
  android.hardware.microphone
  android.hardware.camera
  android.hardware.camera.any
  android.hardware.camera.front
)
for feature in "${required_features[@]}"; do
  grep -Fq "<feature name=\"$feature\" />" "$feature_xml" ||
    fail "missing required audio/camera feature: $feature"
done
pass "${#required_features[@]} native virtio-snd audio and virtual Camera2 features are explicitly declared"

forbidden_features=(
  android.hardware.bluetooth
  android.hardware.fingerprint
  android.hardware.keystore.app_attest_key
  android.hardware.location
  android.hardware.npu
  android.hardware.sensor.accelerometer
  android.hardware.sensor.compass
  android.hardware.telephony
  android.hardware.telephony.cdma
  android.hardware.telephony.gsm
  android.hardware.usb.host
  android.hardware.uwb
  android.hardware.wifi
  android.software.aiseal
  android.software.device_id_attestation
  android.software.verified_boot
  android.software.virtualization_framework
)
for feature in "${forbidden_features[@]}"; do
  grep -Fq "<unavailable-feature name=\"$feature\" />" "$feature_xml" ||
    fail "missing unavailable feature: $feature"
done
pass "${#forbidden_features[@]} unsupported features are explicitly unavailable"

for required in \
    '/system_ext/app/WsaBridge/' \
    '/system/apex/com.android.runtime.apex' \
    '/system/apex/com.android.art.apex' \
    '/vendor/apex/com.android.hardware.graphics.composer.ranchu.apex' \
    '/vendor/bin/hw/android.hardware.media.c2-service-wsa' \
    '/vendor/bin/hw/android.hardware.camera.provider-V1-wsa-service'; do
  grep -Fq "$required" "${installed_files[@]}" ||
    fail "required runtime component is absent: $required"
done
pass "WsaBridge, ART and ranchu HWC3 composer remain installed"

echo "Release audit PASS for $product_out"
