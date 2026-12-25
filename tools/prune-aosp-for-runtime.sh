#!/usr/bin/env bash
set -euo pipefail

usage() {
  echo "usage: AOSP_SOURCE_ROOT=/path/to/aosp $0 [--unprune|--list]" >&2
  echo "  --list  print the directories prune would mark, without changing the tree" >&2
}

mode="prune"
if [[ $# -gt 1 || $# -eq 1 && "$1" != "--unprune" && "$1" != "--list" ]]; then
  usage
  exit 2
fi
if [[ ${1:-} == "--unprune" ]]; then
  mode="unprune"
elif [[ ${1:-} == "--list" ]]; then
  mode="list"
fi

aosp_root="${AOSP_SOURCE_ROOT:-/home/$USER/aosp/src}"
if [[ ! -f "$aosp_root/build/envsetup.sh" ]]; then
  echo "AOSP source root is invalid: $aosp_root" >&2
  exit 1
fi

marker_list="$aosp_root/out/.wsa-find-ignore-created"
fixed_roots=(
  "system/software_defined_vehicle"
  "frameworks/libs/binary_translation"
  "tools/loganalysis"
  "tools/security/fuzzing"
  "packages/apps/DeviceDiagnostics"
  "packages/apps/AvatarPicker"
  "platform_testing/libraries/health/rules"
  "packages/services/display_safety"
  "system/core/init/test_reboot_fs_integrity"
  "test/cts-root"
  "cts/tools/cts-v-host"
  "platform_testing/libraries/sdv"
  "platform_testing/libraries/automotive"
  "platform_testing/libraries/automotive-helpers"
  "platform_testing/tests/automotive"
  "platform_testing/tests/sdv"
  "tools/asuite/aidegen"
  "tools/asuite/aidegen_functional_test"
  "tools/asuite/asuite_plugin"
  "packages/modules/AdServices/adservices/tests/cts"
  "packages/modules/Virtualization/tests/pvmfw"
  "packages/modules/Virtualization/tests/testapk"
  "packages/modules/Virtualization/tests/ComposBenchmarkApp"
  "packages/modules/Virtualization/tests/ComposHostTestCases"
  "packages/modules/Virtualization/tests/TrustyVmBenchmarks"
  "packages/modules/Virtualization/tests/aidl"
  "packages/modules/Virtualization/tests/authfs"
  "packages/modules/Virtualization/tests/backcompat_test"
  "packages/modules/Virtualization/tests/benchmark"
  "packages/modules/Virtualization/tests/benchmark_hostside"
  "packages/modules/Virtualization/tests/com.android.microdroid.test.tenant0"
  "packages/modules/Virtualization/tests/dtcompare"
  "packages/modules/Virtualization/tests/early_vm_test"
  "packages/modules/Virtualization/tests/encrypted_assets"
  "packages/modules/Virtualization/tests/hostside"
  "packages/modules/Virtualization/tests/hypervisor_neverallow_test"
  "packages/modules/Virtualization/tests/no_avf"
  "packages/modules/Virtualization/tests/old_images_avf_test"
  "packages/modules/Virtualization/tests/testapk_no_perm"
  "packages/modules/Virtualization/tests/vendor_images"
  "packages/modules/Virtualization/tests/vm_accessor"
  "packages/modules/Virtualization/tests/vm_attestation"
  "packages/modules/Virtualization/tests/vm_multitenancy"
  "packages/modules/Virtualization/tests/vmbase_example"
  "packages/modules/Virtualization/tests/vmbase_test_vm"
  "packages/modules/Virtualization/tests/vmshareapp"
  "packages/modules/Virtualization/tests/vts"
  "packages/modules/Virtualization/tests/libs/device"
  "packages/modules/Virtualization/android/MicrodroidDemoApp"
  "packages/modules/Virtualization/android/vm_demo_native"
  "packages/modules/SdkExtensions/javatests"
  "packages/modules/common/javatests"
  "frameworks/hardware/interfaces/stats/aidl/vts"
  "hardware/interfaces/neuralnetworks/aidl/vts"
  "device/google/cuttlefish/tests/fastboot"
  "device/google/cuttlefish/tests/graphics"
  "device/google/cuttlefish/tests/hal"
  "device/google/cuttlefish/tests/powerwash"
  "device/google/cuttlefish/tests/recovery"
  "device/google/cuttlefish/tests/reliability"
  "device/google/cuttlefish/tests/ril"
  "device/google/cuttlefish/tests/snapshot"
  "device/google/cuttlefish/tests/src"
  "device/google/cuttlefish/tests/wifi"
  "device/google/cuttlefish/tests/wmediumd_control"
  "device/generic/trusty/pvmfw"
  "tools/asuite/experiments"
  "tools/asuite/plugin_lib"
  "tools/test/desktop"
  "tools/acloud"
  "build/make/tools/edit_monitor"
  "build/make/tools/tool_event_logger"
  "platform_testing/tests/display/hcct"
  "cts/libs/helpers"
  "cts/libs/rollback"
  "cts/helpers"
  "cts/tools/report-integrity-info"
  "cts/tools/cts-device-info"
  "cts/common/device-side/test-app"
  "cts/apps/CtsVerifier"
  "cts/apps/CameraFeatureCombinationVerifier"
  "test/vts-testcase/kernel/bow"
  "test/vts-testcase/kernel/connectivity"
  "test/vts-testcase/hal/neuralnetworks"
  "cts/libs/input"
  "cts/common/device-side/device-info"
  "frameworks/base/tests/InputMethodStressTest"
  "frameworks/base/libs/WindowManager/Shell/multivalentScreenshotTests"
  "frameworks/base/libs/WindowManager/Shell/multivalentTests"
  "frameworks/base/tests/InputMethodIntegrationTests"
  "frameworks/base/tests/Input"
  "frameworks/base/tests/SurfaceViewBufferTests"
  "frameworks/base/tests/RollbackTest"
  "frameworks/base/tests/StagedInstallTest"
  "external/vulkan-validation-layers/android/cts"
  "frameworks/base/tests/CompanionDeviceMultiDeviceTests"
  "cts/common/device-side/bedstead"
  "cts/common/device-side/interactive"
  "prebuilts/sdk/current/androidx/m2repository/androidx/benchmark"
  "prebuilts/sdk/current/androidx/m2repository/androidx/appfunctions/appfunctions-testing"
  "prebuilts/sdk/current/androidx/m2repository/androidx/car/app/app-testing"
  "development/samples/SceneTransitionLayoutDemo/benchmark"
  "frameworks/base/tests/BlobStoreTestUtils"
  "frameworks/base/tests/TaskOrganizerTest"
  "frameworks/base/tests/MirrorWithCropTest"
  "frameworks/libs/systemui/tracinglib/benchmark"
  "frameworks/base/tests/StructuredConcurrencyPerfTests"
  "packages/modules/Connectivity/tests/cts"
  "packages/modules/Connectivity/tests/common"
  "packages/modules/Connectivity/tests/integration"
  "packages/modules/Connectivity/tests/multipacprocessor"
  "packages/modules/Connectivity/tests/benchmark"
  "packages/modules/Connectivity/tests/smoketest"
  "packages/modules/Connectivity/tests/deflake"
  "packages/modules/Connectivity/tests/connresources"
  "packages/modules/NetworkStack/tests"
  "packages/modules/StatsD/tests/apps"
  "frameworks/base/tests/UsageStatsPerfTests"
  "frameworks/base/apct-tests/perftests"
  "external/bouncycastle/mts"
  "packages/apps/TV/tuner/sampletunertvinput"
  "frameworks/base/tests/BatteryStatsPerfTest"
  "frameworks/base/tests/AppMemoryTest"
  "frameworks/base/tests/Tracing"
  "frameworks/base/tests/JobSchedulerPerfTests"
  "frameworks/base/tests/Internal"
  "frameworks/base/tests/TrustTests"
  "frameworks/base/tests/VirtualDeviceTests"
  "frameworks/base/tests/Camera"
  "frameworks/minikin/fuzz"
  "frameworks/base/omapi/aidl/vts"
  "system/libhwbinder/vts/performance"
  "frameworks/base/services/core/xsd/vts"
  "frameworks/base/core/xsd/vts"
  "frameworks/av/media/libstagefright/xmlparser/vts"
  "system/libvintf/xsd/compatibilityMatrix/vts"
  "frameworks/av/media/libmedia/xsd/vts"
  "system/libvintf/xsd/halManifest/vts"
  "test/dittosuite"
  "test/mlts"
  "libnativehelper/tests_mts"
  "art/tools/fuzzer"
  "art/test/odsign"
  "frameworks/base/services/robotests"
  "packages/services/Iwlan"
  "packages/apps/DocumentsUI/perf-tests"
  "packages/apps/DocumentsUI/app-perf-tests"
  "frameworks/base/tests/EnforcePermission/perf-app"
  "platform_testing/libraries/app-helpers/spectatio"
  "platform_testing/libraries/health/runners"
  "platform_testing/libraries/flicker"
  "platform_testing/tests/functional"
  "platform_testing/tests/perf"
  "packages/apps/Traceur/uitests"
  "external/connectedappssdk"
  "external/sl4a"
  "external/cronet/test_runner"
  "system/apex/apexd/apexd_testdata"
  "system/apex/apexer/testdata"
  "frameworks/base/packages/SettingsLib/Spa/screenshot"
  "frameworks/base/tests/InputScreenshotTest"
  "platform_testing/tests/jank"
  "platform_testing/libraries/desktop-test-lib"
  "platform_testing/libraries/launcher-helper"
  "platform_testing/libraries/uiautomator-accessibility"
  "platform_testing/libraries/system-helpers"
  "platform_testing/libraries/app-helpers"
  "platform_testing/libraries/motion/experimental"
  "platform_testing/libraries/motion/golden_updater"
  "platform_testing/tests/microbenchmarks"
  "platform_testing/tests/health"
  "packages/modules/AdServices/adservices/libraries/health"
  "platform_testing/tests/apphealth"
  "platform_testing/libraries/systemui-helper"
  "platform_testing/libraries/systemui-tapl"
  "packages/modules/AdServices/adservices/tests/jetpack"
  "packages/modules/AdServices/adservices/tests/perf"
  "packages/modules/AdServices/adservices/tests/unittest"
  "packages/modules/AdServices/adservices/tests/endtoends"
  "frameworks/base/tests/FlickerTests"
  "packages/modules/Nfc/NfcNci/testutils"
  "packages/modules/AdServices/adservices/libraries/device-collectors"
  "external/wycheproof"
  "external/mobly-bundled-snippets"
  "external/python/snippet-uiautomator"
  "build/release/aconfig/trunk_staging"
  "build/release/aconfig/ap2a"
  "build/release/aconfig/eng"
  "build/release/automotive"
  "build/release/sdv"
)
never_prune=(
  "cts"
  "cts/tests"
  "platform_testing/libraries/health/composers"
  "device/google/cuttlefish/tests"
  "platform_testing"
  "platform_testing/tests"
  "test"
  "build/blueprint/gobtools/test"
  "build/soong/test_suites"
  "test/vts/tools/vts-core-tradefed"
  "test/vts/tools/vts-core-tradefed/tests"
  "art/test"
  "frameworks/libs/modules-utils/java/com/android/modules/utils/testing"
  "frameworks/native/libs/binder/rust/tests"
  "frameworks/native/libs/binder/tests"
  "frameworks/av/media/utils/tests"
  "packages/modules/AdServices/adservices/tests"
  "packages/modules/Bluetooth/system/test"
  "packages/modules/Connectivity/tests"
  "packages/modules/Connectivity/tests/unit"
  "packages/modules/SdkExtensions/java/android/os/ext/testing"
  "frameworks/native/services/gpuservice/tests"
  "frameworks/native/cmds/installd/tests"
  "packages/modules/DnsResolver/tests"
  "system/vold/tests"
  "system/chre/test"
  "frameworks/base/ravenwood/tests"
  "frameworks/native/services/surfaceflinger/tests"
  "system/sepolicy/tests"
  "system/authgraph/tests"
  "system/testing"
  "tools/netsim/next/testing"
  "system/keymint/tests"
  "system/tools/sysprop/tests"
  "system/tools/aidl/tests"
  "tools/asuite/adevice"
  "tools/asuite/atest"
  "tools/test"
  "frameworks/base/packages/SystemUI/tests"
  "prebuilts/sdk/current/androidx/m2repository/androidx/test"
  "external/android_onboarding/java/com/android/onboarding/datastore/testing"
  "external/android_onboarding/java/com/android/onboarding/control/testing"
  "external/android_onboarding/java/com/android/onboarding/flags/testing"
  "external/android_onboarding/java/com/android/onboarding/versions/testing"
  "external/android_onboarding/java/com/android/onboarding/contracts/testing"
  "external/android_onboarding/java/com/android/onboarding/tasks/testing"
  "external/android_onboarding/java/com/android/onboarding/testing"
  "frameworks/base/packages/SystemUI/customization/tests"
  "frameworks/base/packages/SystemUI/compose/scene/tests"
  "packages/modules/StatsD/tests"
  "platform_testing/libraries/runner"
  "cts/tools/cts-tradefed/tests"
  "external/deqp/android/cts/runner/tests"
  "tools/platform-compat/java/android/compat/testing"
  "frameworks/base/tests"
  "frameworks/libs/modules-utils/java/com/android/modules/utils/build/testing"
  "packages/modules/SdkExtensions/java/com/android/os/ext/testing"
  "test/catbox/tools/catbox-tradefed/tests"
  "external/cronet/tot/build/rust/tests"
  "external/cronet/stable/build/rust/tests"
  "external/cronet/tot/testing"
  "external/cronet/stable/testing"
  "cts/flags/tests"
  "external/grpc-grpc-java/testing"
  "packages/modules/Virtualization/tests"
  "packages/modules/Bluetooth/system/gd/packet/parser/test"
  "libnativehelper/tests"
  "system/gatekeeper/rust/tests"
  "system/netd/tests"
  "packages/modules/DnsResolver/rust/src/doh/tests"
  "external/avb/test"
  "system/timezone/testing"
  "libcore/luni/src/test"
  "libcore/ojluni/src/test"
  "cts/libs/runner"
)

unprune_markers() {
  if [[ ! -f "$marker_list" ]]; then
    echo "no marker list found at $marker_list"
    return
  fi
  while IFS= read -r relative; do
    [[ -z "$relative" ]] && continue
    path="$aosp_root/$relative/.find-ignore"
    if [[ -f "$path" && ! -s "$path" ]]; then
      rm -f "$path"
    fi
  done < "$marker_list"
  rm -f "$marker_list"
  echo "removed WSA-created .find-ignore markers"
}

if [[ "$mode" == "unprune" ]]; then
  unprune_markers
  exit
fi

if [[ "$mode" == "prune" ]]; then
  mkdir -p "$aosp_root/out"
  touch "$marker_list"
fi

add_marker() {
  local relative="$1"
  local protected
  for protected in "${never_prune[@]}"; do
    if [[ "$relative" == "$protected" ]]; then
      return
    fi
  done
  local directory="$aosp_root/$relative"
  local marker="$directory/.find-ignore"
  [[ -d "$directory" ]] || return
  if [[ "$mode" == "list" ]]; then
    printf '%s\n' "$relative"
    return
  fi
  if [[ -e "$marker" ]]; then
    # Re-record markers created by an earlier run (for example after out/ was
    # deleted), but never claim an upstream-tracked .find-ignore.
    if [[ ! -s "$marker" ]] &&
       ! git -C "$directory" ls-files --error-unmatch .find-ignore >/dev/null 2>&1; then
      printf '%s\n' "$relative" >> "$marker_list"
    fi
    return
  fi
  : > "$marker"
  printf '%s\n' "$relative" >> "$marker_list"
}

for relative in "${fixed_roots[@]}"; do
  add_marker "$relative"
done

# Keep only the runner fixture under the otherwise pruned CTS test tree.
for child in "$aosp_root"/cts/tests/*; do
  [[ -d "$child" ]] || continue
  relative="${child#$aosp_root/}"
  [[ "$relative" == "cts/tests/core" ]] && continue
  add_marker "$relative"
done

while IFS= read -r -d '' relative; do
  add_marker "$relative"
done < <(
  cd "$aosp_root"
  find . \
    -path './.git' -prune -o \
    -path './.repo' -prune -o \
    -path './out' -prune -o \
      \( \
        -type d \( -name tests -o -name test -o -name testing -o \
          -name benchmarks -o -name androidTest -o -name androidTests -o \
          -name hostsidetests -o -path '*/xsd/vts' -o -path '*/xsd/*/vts' \) \
        -o \( -type d -name vts -path './hardware/interfaces/*' \) \
      \) \
    -printf '%P\0'
)

[[ "$mode" == "list" ]] && exit 0

sort -u -o "$marker_list" "$marker_list"
created="$(wc -l < "$marker_list")"
echo "created $created reversible .find-ignore markers in $aosp_root"
