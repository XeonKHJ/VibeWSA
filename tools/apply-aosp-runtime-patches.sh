#!/usr/bin/env bash
set -euo pipefail

aosp_root="${AOSP_SOURCE_ROOT:-/home/$USER/aosp/src}"
project="$aosp_root/platform_testing"
build_file="$project/Android.bp"
script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [[ ! -f "$project/Android.bp" ]]; then
  echo "AOSP platform_testing project is invalid: $project" >&2
  exit 1
fi

python3 "$script_dir/patch-aosp-release-product.py" "$aosp_root"

cuttlefish_device_mk="$aosp_root/device/google/cuttlefish/shared/device.mk"
python3 - "$cuttlefish_device_mk" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = "$(call soong_config_set_bool,cuttlefish_config,use_general_files,true)\n"
patched = """ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
$(call soong_config_set_bool,cuttlefish_config,use_general_files,true)
endif
"""
if patched in text:
    print("Cuttlefish generic init package guard is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, patched))
    print("applied Cuttlefish generic init package guard for Hyper-V")
else:
    raise SystemExit("could not uniquely locate Cuttlefish use_general_files switch")
PY

cuttlefish_bluetooth_mk="$aosp_root/device/google/cuttlefish/shared/bluetooth/device_vendor.mk"
python3 - "$cuttlefish_bluetooth_mk" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = "ifeq ($(BOARD_HAVE_BLUETOOTH), true)\n"
patched = """BOARD_HAVE_BLUETOOTH_EFFECTIVE := $(BOARD_HAVE_BLUETOOTH)
ifneq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
BOARD_HAVE_BLUETOOTH_EFFECTIVE := false
endif
ifeq ($(BOARD_HAVE_BLUETOOTH_EFFECTIVE), true)
"""
if patched in text:
    print("Cuttlefish Bluetooth Hyper-V exclusion is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, patched))
    print("applied Cuttlefish Bluetooth Hyper-V exclusion")
else:
    raise SystemExit("could not uniquely locate Cuttlefish Bluetooth condition")
PY

cuttlefish_phone_vendor_mk="$aosp_root/device/google/cuttlefish/shared/phone/device_vendor.mk"
python3 - "$cuttlefish_phone_vendor_mk" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = """PRODUCT_VENDOR_PROPERTIES += \\
    ro.frp.pst=/dev/block/by-name/frp
"""
patched = """ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_VENDOR_PROPERTIES += \\
    ro.frp.pst=/dev/block/by-name/frp
endif
"""
if patched in text:
    print("Cuttlefish FRP Hyper-V override is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, patched))
    print("applied Cuttlefish FRP Hyper-V override")
else:
    raise SystemExit("could not uniquely locate Cuttlefish FRP property")
PY

cuttlefish_shared_device_mk="$aosp_root/device/google/cuttlefish/shared/device.mk"
python3 - "$cuttlefish_shared_device_mk" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = """PRODUCT_PACKAGES += \\
    CuttlefishService \\
    socket_vsock_proxy \\
"""
patched = """ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_PACKAGES += CuttlefishService
endif

PRODUCT_PACKAGES += \\
    socket_vsock_proxy \\
"""
if patched in text:
    print("Cuttlefish service Hyper-V exclusion is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, patched))
    print("applied Cuttlefish service Hyper-V exclusion")
else:
    raise SystemExit("could not uniquely locate CuttlefishService package")
PY

cuttlefish_graphics_mk="$aosp_root/device/google/cuttlefish/shared/graphics/device_vendor.mk"
python3 - "$cuttlefish_graphics_mk" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = """ifeq ($(TARGET_VULKAN_SUPPORT),true)
PRODUCT_PACKAGES += com.google.cf.vulkan.pastel
endif
"""
patched = """ifeq ($(TARGET_VULKAN_SUPPORT),true)
ifeq ($(filter 1 true,$(WSA_GPU_P)),)
PRODUCT_PACKAGES += com.google.cf.vulkan.pastel
endif
endif
"""
if patched in text:
    print("Cuttlefish Vulkan APEX Hyper-V exclusion is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, patched))
    print("excluded the Cuttlefish Vulkan APEX from GPU-P Hyper-V builds")
else:
    raise SystemExit("could not uniquely locate the Cuttlefish Vulkan APEX package")
PY

soong_file="$aosp_root/build/soong/ui/build/soong.go"
python3 - "$soong_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = "\tinvocationEnv := make(map[string]string)\n"
patched = """	invocationEnv := make(map[string]string)
	for _, name := range []string{"GOMEMLIMIT", "GOGC", "GOMAXPROCS"} {
		if value := os.Getenv(name); value != "" {
			invocationEnv[name] = value
		}
	}
"""
if patched in text:
    print("Soong Go memory environment propagation is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, patched))
    print("applied Soong Go memory environment propagation")
else:
    raise SystemExit("could not uniquely locate Soong invocation environment")
PY

python3 - "$build_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = """test_package {
    name: "emulator_tests",
    tests: [
        "mediaframeworktest",
        "CtsFragmentTestCases",
        "HelloWorldTests",
    ],
"""
patched = original.replace("    tests: [", "    tests_if_exist_common: [")
if patched in text and original not in text:
    print("platform_testing runtime patch is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, patched))
    print("applied platform_testing runtime patch")
else:
    raise SystemExit("could not uniquely locate the emulator_tests package")
PY

platform_testing_file="$aosp_root/platform_testing/Android.bp"
python3 - "$platform_testing_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
module_name = 'name: "continuous_instrumentation_tests"'
marker = text.index(module_name)
package_start = text.rfind("test_package {", 0, marker)
device_fields = text.index("\n    device_first_tests:", marker)
section = text[package_start:device_fields]
if "\n    tests: [],\n" in section:
    print("continuous_instrumentation_tests patch is already applied")
else:
    start = text.index("\n    tests: [", marker, device_fields)
    path.write_text(text[:start] + "\n    tests: [],\n" + text[device_fields:])
    print("made continuous_instrumentation_tests dependencies optional")
PY

python3 - "$platform_testing_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
module_name = 'name: "platform_tests"'
marker = text.index(module_name)
package_start = text.rfind("test_package {", 0, marker)
next_package = text.index("\ntest_package {", marker)
section = text[package_start:next_package]
if "\n    tests: [],\n" in section:
    print("platform_tests required lists are already cleared")
else:
    start = text.index("\n    tests: [", marker, next_package)
    device_first = text.index("\n    device_first_tests:", marker, next_package)
    text = text[:start] + "\n    tests: [],\n" + text[device_first:]
    device_first = text.index("\n    device_first_tests:", marker)
    device_both = text.index("\n    device_both_tests:", device_first)
    text = text[:device_first] + "\n    device_first_tests: [],\n" + text[device_both:]
    device_both = text.index("\n    device_both_tests:", marker)
    host_tests = text.index("\n    host_tests:", device_both)
    text = text[:device_both] + "\n    device_both_tests: [],\n" + text[host_tests:]
    host_tests = text.index("\n    host_tests:", marker)
    optional_common = text.index("\n    tests_if_exist_common:", host_tests)
    text = text[:host_tests] + "\n    host_tests: [],\n" + text[optional_common:]
    path.write_text(text)
    print("cleared platform_tests required device and host lists")
PY

python3 - "$platform_testing_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
module_name = 'name: "continuous_instrumentation_metric_tests"'
marker = text.index(module_name)
package_start = text.rfind("test_package {", 0, marker)
device_fields = text.index("\n    device_first_tests:", marker)
section = text[package_start:device_fields]
if "\n    tests: [],\n" in section:
    print("continuous_instrumentation_metric_tests patch is already applied")
else:
    start = text.index("\n    tests: [", marker, device_fields)
    text = text[:start] + "\n    tests: [],\n" + text[device_fields:]

device_fields = text.index("\n    device_first_tests:", marker)
device_both = text.index("\n    device_both_tests:", device_fields)
text = text[:device_fields] + "\n    device_first_tests: [],\n" + text[device_both:]
host_tests = text.index("\n    host_tests:", marker)
dist = text.index("\n    dist:", host_tests)
text = text[:host_tests] + "\n    host_tests: [],\n" + text[dist:]
path.write_text(text)
print("cleared continuous_instrumentation_metric_tests required lists")
PY

python3 - "$platform_testing_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()


def clear_field(value: str, module: str, field: str, next_field: str) -> str:
    module_name = f'name: "{module}"'
    marker = value.index(module_name)
    package_end = value.index("\ntest_package {", marker)
    start = value.index(f"\n    {field}:", marker, package_end)
    end = value.index(f"\n    {next_field}:", start, package_end)
    replacement = f"\n    {field}: [],\n"
    if value[start:end] == replacement:
        return value
    return value[:start] + replacement + value[end:]


updated = text
for module in ("continuous_native_tests", "continuous_native_metric_tests"):
    updated = clear_field(
        updated,
        module,
        "device_first_tests",
        "device_both_tests",
    )
    updated = clear_field(
        updated,
        module,
        "device_both_tests",
        "tests_if_exist_device_both",
    )

if updated != text:
    path.write_text(updated)
    print("cleared continuous native test aggregate required lists")
else:
    print("continuous native test aggregate patch is already applied")
PY

system_image_file="$aosp_root/build/make/target/product/generic/Android.bp"
python3 - "$system_image_file" <<'PY'
from pathlib import Path
import re
import sys

path = Path(sys.argv[1])
text = path.read_text()
entries = (
    '        "schedtest", // base_system\n',
    '        "tradeinmode", // base_system\n',
    '                "DeviceDiagnostics", // handheld_system - internal\n',
)
duplicates = [entry for entry in entries if text.count(entry) > 1]
if duplicates:
    raise SystemExit("could not uniquely locate pruned system image entries")

updated = text
for entry in entries:
    updated = updated.replace(entry, "", 1)

updated = re.sub(
    r'(select\(soong_config_variable\("cuttlefish_config", "wsa_release"\), \{\n\s*)"true":',
    r"\1true:",
    updated,
)

runtime_original = '''        "virtual_camera", // handheld_system // release_package_virtual_camera
        "vold", // base_system
        "vr", // handheld_system
        "watchdogd", // base_system
        "wifi.rc", // base_system
        "wm", // base_system
    ] + select(release_flag("RELEASE_NATIVE_OMAPI"), {
        true: [
            "omapi",
        ],
        default: [],
    }) +
    // Include omapi daemon in system_image_defaults when any target-isolated
    // flag (e.g. RELEASE_NATIVE_OMAPI_{SOMETHING}) is enabled.
    select(release_flag("RELEASE_NATIVE_OMAPI_CUTTLEFISH"), {
        true: [
            "omapi",
        ],
        default: [],
    }) + select(release_flag("RELEASE_PLATFORM_VERSION_CODENAME"), {
'''
runtime_patched = '''        "vold", // base_system
        "vr", // handheld_system
        "watchdogd", // base_system
        "wifi.rc", // base_system
        "wm", // base_system
    ] + select(soong_config_variable("cuttlefish_config", "wsa_trimmed"), {
        true: [],
        default: [
            "virtual_camera", // handheld_system // release_package_virtual_camera
        ],
    }) + select((
        soong_config_variable("cuttlefish_config", "wsa_trimmed"),
        release_flag("RELEASE_NATIVE_OMAPI"),
    ), {
        (true, default): [],
        (default, true): [
            "omapi",
        ],
        (default, default): [],
    }) + select((
        soong_config_variable("cuttlefish_config", "wsa_trimmed"),
        release_flag("RELEASE_NATIVE_OMAPI_CUTTLEFISH"),
    ), {
        (true, default): [],
        (default, true): [
            "omapi",
        ],
        (default, default): [],
    }) + select(release_flag("RELEASE_PLATFORM_VERSION_CODENAME"), {
'''
runtime_prev = runtime_patched.replace('"wsa_trimmed"', '"wsa_release"')
runtime_legacy = '''        "vold", // base_system
        "vr", // handheld_system
        "watchdogd", // base_system
        "wifi.rc", // base_system
        "wm", // base_system
    ] + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
        true: [],
        default: [
            "virtual_camera", // handheld_system // release_package_virtual_camera
        ],
    }) + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
        true: [],
        default: select(release_flag("RELEASE_NATIVE_OMAPI"), {
            true: [
                "omapi",
            ],
            default: [],
        }),
    }) + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
        true: [],
        default: select(release_flag("RELEASE_NATIVE_OMAPI_CUTTLEFISH"), {
            true: [
                "omapi",
            ],
            default: [],
        }),
    }) + select(release_flag("RELEASE_PLATFORM_VERSION_CODENAME"), {
'''
runtime_intermediate = runtime_prev.replace(
    "(default, default): []",
    "default: []",
)
if runtime_patched not in updated:
    if runtime_prev in updated:
        updated = updated.replace(runtime_prev, runtime_patched, 1)
    elif runtime_intermediate in updated:
        updated = updated.replace(runtime_intermediate, runtime_patched, 1)
    elif runtime_legacy in updated:
        updated = updated.replace(runtime_legacy, runtime_patched, 1)
    elif updated.count(runtime_original) == 1:
        updated = updated.replace(runtime_original, runtime_patched, 1)
    else:
        raise SystemExit("could not uniquely locate WSA runtime system-image dependencies")

aiseal_original = '''    }) + select(release_flag("RELEASE_AISEAL_FRAMEWORK"), {
        true: [
            "aisealhostservice", // base_system (RELEASE_AISEAL_FRAMEWORK)
            "AppSearchAiSealConfig", // base_system (RELEASE_AISEAL_FRAMEWORK)
        ],
        default: [],
    }) + select(release_flag("RELEASE_MEDIAMETRICS_MODULE"), {
'''
aiseal_patched = '''    }) + select((
        soong_config_variable("cuttlefish_config", "wsa_trimmed"),
        release_flag("RELEASE_AISEAL_FRAMEWORK"),
    ), {
        (true, default): [],
        (default, true): [
            "aisealhostservice", // base_system (RELEASE_AISEAL_FRAMEWORK)
            "AppSearchAiSealConfig", // base_system (RELEASE_AISEAL_FRAMEWORK)
        ],
        (default, default): [],
    }) + select(release_flag("RELEASE_MEDIAMETRICS_MODULE"), {
'''
aiseal_prev = aiseal_patched.replace('"wsa_trimmed"', '"wsa_release"')
aiseal_legacy = '''    }) + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
        true: [],
        default: select(release_flag("RELEASE_AISEAL_FRAMEWORK"), {
            true: [
                "aisealhostservice", // base_system (RELEASE_AISEAL_FRAMEWORK)
                "AppSearchAiSealConfig", // base_system (RELEASE_AISEAL_FRAMEWORK)
            ],
            default: [],
        }),
    }) + select(release_flag("RELEASE_MEDIAMETRICS_MODULE"), {
'''
aiseal_intermediate = aiseal_prev.replace(
    "(default, default): []",
    "default: []",
)
if aiseal_patched not in updated:
    if aiseal_prev in updated:
        updated = updated.replace(aiseal_prev, aiseal_patched, 1)
    elif aiseal_intermediate in updated:
        updated = updated.replace(aiseal_intermediate, aiseal_patched, 1)
    elif aiseal_legacy in updated:
        updated = updated.replace(aiseal_legacy, aiseal_patched, 1)
    elif updated.count(aiseal_original) == 1:
        updated = updated.replace(aiseal_original, aiseal_patched, 1)
    else:
        raise SystemExit("could not uniquely locate WSA AiSeal system-image dependencies")

wsa_app_lines = (
    '                "BluetoothMidiService", // handheld_system\n',
    '                "CallLogBackup", // telephony_system\n',
    '                "CameraExtensionsProxy", // handheld_system\n',
    '                "CarrierDefaultApp", // telephony_system\n',
    '                "CellBroadcastLegacyApp", // telephony_system\n',
    '                "CompanionDeviceManager", // media_system\n',
    '                "DeviceAsWebcam", // handheld_system\n',
    '                "MmsService", // handheld_system\n',
    '                "ONS", // telephony_system\n',
    '                "SimAppDialog", // handheld_system\n',
    '                "Stk", // generic_system\n',
    '                "Tag", // generic_system\n',
    '                "TeleService", // handheld_system\n',
    '                "Traceur", // handheld_system\n',
    '                "adbd_system_api", // base_system\n',
    '                "com.android.cellbroadcast", // telephony_system\n',
    '                "com.android.nfc_extras", // ok\n',
)
app_select_marker = '''            ] + select((
                release_flag("RELEASE_NATIVE_OMAPI"),
'''
app_select_prev = '''            ] + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
                true: [],
                default: [
                    "BluetoothMidiService",
                    "CallLogBackup",
                    "CameraExtensionsProxy",
                    "CarrierDefaultApp",
                    "CellBroadcastLegacyApp",
                    "CompanionDeviceManager",
                    "DeviceAsWebcam",
                    "MmsService",
                    "ONS",
                    "SimAppDialog",
                    "Stk",
                    "Tag",
                    "TeleService",
                    "Traceur",
                    "adbd_system_api",
                    "com.android.cellbroadcast",
                    "com.android.nfc_extras",
                ],
            }) + select((
'''
app_select_patched = '''            ] + select(soong_config_variable("cuttlefish_config", "wsa_trimmed"), {
                true: [],
                default: [
                    "BluetoothMidiService",
                    "CallLogBackup",
                    "CameraExtensionsProxy",
                    "CarrierDefaultApp",
                    "CellBroadcastLegacyApp",
                    "CompanionDeviceManager",
                    "DeviceAsWebcam",
                    "MmsService",
                    "ONS",
                    "SimAppDialog",
                    "Stk",
                    "Tag",
                    "TeleService",
                    "Traceur",
                    "com.android.cellbroadcast",
                    "com.android.nfc_extras",
                ],
            }) + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
                true: [],
                default: [
                    "adbd_system_api",
                ],
            }) + select((
'''
app_select_present = app_select_patched.split(' + select((', 1)[0]
if app_select_present not in updated:
    if app_select_prev in updated:
        updated = updated.replace(app_select_prev, app_select_patched, 1)
    else:
        for entry in wsa_app_lines:
            if entry in updated:
                updated = updated.replace(entry, "", 1)
        if updated.count(app_select_marker) != 1:
            raise SystemExit("could not uniquely locate WSA app system-image dependencies")
        updated = updated.replace(
            app_select_marker,
            app_select_patched + '                release_flag("RELEASE_NATIVE_OMAPI"),\n',
            1,
        )

secure_original = '''            }) + select((
                release_flag("RELEASE_NATIVE_OMAPI"),
                release_flag("RELEASE_NATIVE_OMAPI_CUTTLEFISH"),
            ), {
                (true, default): [],
                (default, true): [],
                (default, default): [
                    "SecureElement", // handheld_system
                ],
            }) + select(release_flag("RELEASE_ONDEVICE_INTELLIGENCE_MODULE"), {
'''
secure_patched = '''            }) + select((
                soong_config_variable("cuttlefish_config", "wsa_trimmed"),
                release_flag("RELEASE_NATIVE_OMAPI"),
                release_flag("RELEASE_NATIVE_OMAPI_CUTTLEFISH"),
            ), {
                (true, default, default): [],
                (default, true, default): [],
                (default, default, true): [],
                (default, default, default): [
                    "SecureElement", // handheld_system
                ],
            }) + select(release_flag("RELEASE_ONDEVICE_INTELLIGENCE_MODULE"), {
'''
secure_prev = secure_patched.replace('"wsa_trimmed"', '"wsa_release"')
secure_legacy = '''            }) + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
                true: [],
                default: select((
                    release_flag("RELEASE_NATIVE_OMAPI"),
                    release_flag("RELEASE_NATIVE_OMAPI_CUTTLEFISH"),
                ), {
                    (true, default): [],
                    (default, true): [],
                    (default, default): [
                        "SecureElement", // handheld_system
                    ],
                }),
            }) + select(release_flag("RELEASE_ONDEVICE_INTELLIGENCE_MODULE"), {
'''
secure_intermediate = secure_prev.replace(
    '''                (default, default, default): [
                    "SecureElement", // handheld_system
                ],
            }) + select(release_flag("RELEASE_ONDEVICE_INTELLIGENCE_MODULE"), {
''',
    '''                (default, default, default): [
                    "SecureElement", // handheld_system
                ],
                default: [],
            }) + select(release_flag("RELEASE_ONDEVICE_INTELLIGENCE_MODULE"), {
''',
)
if secure_patched not in updated:
    if secure_prev in updated:
        updated = updated.replace(secure_prev, secure_patched, 1)
    elif secure_intermediate in updated:
        updated = updated.replace(secure_intermediate, secure_patched, 1)
    elif secure_legacy in updated:
        updated = updated.replace(secure_legacy, secure_patched, 1)
    elif updated.count(secure_original) == 1:
        updated = updated.replace(secure_original, secure_patched, 1)
    else:
        raise SystemExit("could not uniquely locate WSA SecureElement system-image dependencies")

vdm_original = '''            }) + select(release_flag("RELEASE_PACKAGE_COMPUTER_CONTROL"), {
                true: [
                    "VirtualDeviceManager", // media_system (RELEASE_PACKAGE_COMPUTER_CONTROL)
                ],
                default: [],
            }) + select(release_flag("RELEASE_CROSS_DEVICE_SYNC"), {
'''
vdm_patched = '''            }) + select((
                soong_config_variable("cuttlefish_config", "wsa_trimmed"),
                release_flag("RELEASE_PACKAGE_COMPUTER_CONTROL"),
            ), {
                (true, default): [],
                (default, true): [
                    "VirtualDeviceManager", // media_system (RELEASE_PACKAGE_COMPUTER_CONTROL)
                ],
                (default, default): [],
            }) + select(release_flag("RELEASE_CROSS_DEVICE_SYNC"), {
'''
vdm_prev = vdm_patched.replace('"wsa_trimmed"', '"wsa_release"')
vdm_legacy = '''            }) + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
                true: [],
                default: select(release_flag("RELEASE_PACKAGE_COMPUTER_CONTROL"), {
                    true: [
                        "VirtualDeviceManager", // media_system (RELEASE_PACKAGE_COMPUTER_CONTROL)
                    ],
                    default: [],
                }),
            }) + select(release_flag("RELEASE_CROSS_DEVICE_SYNC"), {
'''
vdm_intermediate = vdm_prev.replace(
    "(default, default): []",
    "default: []",
)
if vdm_patched not in updated:
    if vdm_prev in updated:
        updated = updated.replace(vdm_prev, vdm_patched, 1)
    elif vdm_intermediate in updated:
        updated = updated.replace(vdm_intermediate, vdm_patched, 1)
    elif vdm_legacy in updated:
        updated = updated.replace(vdm_legacy, vdm_patched, 1)
    elif updated.count(vdm_original) == 1:
        updated = updated.replace(vdm_original, vdm_patched, 1)
    else:
        raise SystemExit("could not uniquely locate WSA VirtualDeviceManager dependency")

telephony_provider_original = '''            }) + select(soong_config_variable("ANDROID_MULTIUSER", "PRODUCT_USE_HSUM"), {
                true: [
                    "TelephonyProviderHsum",
                ],
                default: [
                    "TelephonyProvider", // handheld_system
                ],
            }) + select(release_flag("RELEASE_DEPRECATE_RUNTIME_APEX"), {
'''
telephony_provider_patched = '''            }) + select((
                soong_config_variable("cuttlefish_config", "wsa_trimmed"),
                soong_config_variable("ANDROID_MULTIUSER", "PRODUCT_USE_HSUM"),
            ), {
                (true, default): [],
                (default, true): [
                    "TelephonyProviderHsum",
                ],
                (default, default): [
                    "TelephonyProvider", // handheld_system
                ],
            }) + select(release_flag("RELEASE_DEPRECATE_RUNTIME_APEX"), {
'''
telephony_provider_prev = telephony_provider_patched.replace('"wsa_trimmed"', '"wsa_release"')
telephony_provider_legacy = '''            }) + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
                true: [],
                default: select(soong_config_variable("ANDROID_MULTIUSER", "PRODUCT_USE_HSUM"), {
                    true: [
                        "TelephonyProviderHsum",
                    ],
                    default: [
                        "TelephonyProvider", // handheld_system
                    ],
                }),
            }) + select(release_flag("RELEASE_DEPRECATE_RUNTIME_APEX"), {
'''
if telephony_provider_patched not in updated:
    if telephony_provider_prev in updated:
        updated = updated.replace(
            telephony_provider_prev,
            telephony_provider_patched,
            1,
        )
    elif telephony_provider_legacy in updated:
        updated = updated.replace(
            telephony_provider_legacy,
            telephony_provider_patched,
            1,
        )
    elif updated.count(telephony_provider_original) == 1:
        updated = updated.replace(
            telephony_provider_original,
            telephony_provider_patched,
            1,
        )
    else:
        raise SystemExit("could not uniquely locate WSA TelephonyProvider dependency")

logpersist_original = '''    deps: [
        // DO NOT update this list. Instead, update the system_image_defaults to
        // sync with the base_system.mk
        "logpersist.start", // cf only
    ],
'''
logpersist_patched = '''    deps: select(soong_config_variable("cuttlefish_config", "wsa_release"), {
        true: [],
        default: [
            "logpersist.start", // cf only
        ],
    }),
'''
if logpersist_patched not in updated:
    if updated.count(logpersist_original) != 1:
        raise SystemExit("could not uniquely locate WSA logpersist dependency")
    updated = updated.replace(logpersist_original, logpersist_patched, 1)

if updated != text:
    path.write_text(updated)
    print("removed pruned modules from generic system image defaults")
else:
    print("generic system image runtime patch is already applied")
PY

mainline_file="$aosp_root/packages/modules/common/build/Android.bp"
python3 - "$mainline_file" <<'PY'
from pathlib import Path
import re
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = '''        "com.android.adbd",
        "com.android.adservices",
'''
patched = '''        "com.android.adservices",
'''
updated = text
updated = re.sub(
    r'(select\(soong_config_variable\("cuttlefish_config", "wsa_release"\), \{\n\s*)"true":',
    r"\1true:",
    updated,
)
if original in updated:
    if updated.count(original) != 1:
        raise SystemExit("could not uniquely locate com.android.adbd mainline dependency")
    updated = updated.replace(original, patched, 1)

select_original = '''    ] + select(product_variable("use_debug_art"), {
'''
select_patched = '''    ] + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
        true: [],
        default: [
            "com.android.adbd",
        ],
    }) + select(product_variable("use_debug_art"), {
'''
if select_patched not in updated:
    if updated.count(select_original) != 1:
        raise SystemExit("could not uniquely locate WSA mainline module select")
    updated = updated.replace(select_original, select_patched, 1)

if updated != text:
    path.write_text(updated)
    print("made adbd mainline APEX conditional for Hyper-V user")
else:
    print("adbd mainline APEX release patch is already applied")
PY

python3 - "$aosp_root" <<'PY'
from pathlib import Path
import os
import re
import sys

root = Path(sys.argv[1])
entry = re.compile(
    r'(?m)^[ \t]*"test_com\.android\.[^"\n]+",[ \t]*\n'
)
inline = re.compile(
    r'(?m)^([ \t]*apex_available:[ \t]*)'
    r'\["test_com\.android\.[^"\]]+"\],[ \t]*$'
)
removed = 0
for directory, child_dirs, files in os.walk(root):
    child_dirs[:] = [
        child
        for child in child_dirs
        if child not in (".git", ".repo", "out")
    ]
    if "Android.bp" not in files:
        continue
    path = Path(directory) / "Android.bp"
    text = path.read_text(errors="ignore")
    updated, line_count = entry.subn("", text)
    updated, inline_count = inline.subn(r"\1[],", updated)
    count = line_count + inline_count
    if count:
        path.write_text(updated)
        removed += count

if removed:
    print(f"removed {removed} pruned test APEX availability references")
else:
    print("test APEX availability patch is already applied")
PY

screenshot_file="$aosp_root/platform_testing/libraries/screenshot/Android.bp"
python3 - "$screenshot_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
module_name = 'name: "platform-screenshot-diff-test"'
if module_name not in text:
    print("screenshot test module patch is already applied")
else:
    start = text.index("android_test {")
    end_marker = "\n}\n\nandroid_library"
    end = text.index(end_marker, start) + 2
    block = text[start:end]
    if module_name not in block:
        raise SystemExit("could not uniquely locate the screenshot test module")
    path.write_text(text[:start] + text[end:])
    print("removed platform-screenshot-diff-test module")
PY

settings_test_file="$aosp_root/frameworks/base/packages/SettingsProvider/Android.bp"
python3 - "$settings_test_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
module_name = 'name: "SettingsProviderTest"'
if module_name not in text:
    print("SettingsProviderTest patch is already applied")
else:
    marker = text.index(module_name)
    start = text.rfind("android_test {", 0, marker)
    end = text.index("\n}\n\naconfig_declarations", start) + 2
    block = text[start:end]
    if module_name not in block:
        raise SystemExit("could not uniquely locate SettingsProviderTest")
    path.write_text(text[:start] + text[end:])
    print("removed SettingsProviderTest module")
PY

statsd_tests_file="$aosp_root/packages/modules/StatsD/tests/Android.bp"
python3 - "$statsd_tests_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
module_name = 'name: "CtsStatsdHostTestCases"'
if module_name not in text:
    print("CtsStatsdHostTestCases patch is already applied")
else:
    marker = text.index(module_name)
    start = text.rfind("java_test_host {", 0, marker)
    block = text[start:]
    if module_name not in block:
        raise SystemExit("could not uniquely locate CtsStatsdHostTestCases")
    path.write_text(text[:start].rstrip() + "\n")
    print("removed CtsStatsdHostTestCases module")
PY

nativehelper_tests_file="$aosp_root/libnativehelper/tests/Android.bp"
python3 - "$nativehelper_tests_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
module_name = 'name: "LibnativehelperInternalTestCases"'
if module_name not in text:
    print("LibnativehelperInternalTestCases patch is already applied")
else:
    marker = text.index(module_name)
    start = text.rfind("android_test {", 0, marker)
    block = text[start:]
    if module_name not in block:
        raise SystemExit("could not uniquely locate LibnativehelperInternalTestCases")
    path.write_text(text[:start].rstrip() + "\n")
    print("removed LibnativehelperInternalTestCases module")
PY

connectivity_unit_file="$aosp_root/packages/modules/Connectivity/tests/unit/Android.bp"
python3 - "$connectivity_unit_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
module_name = 'name: "ConnectivityUnitTestsLib"'
if module_name not in text:
    print("ConnectivityUnitTestsLib patch is already applied")
else:
    marker = text.index(module_name)
    start = text.rfind("android_library {", 0, marker)
    if module_name not in text[start:]:
        raise SystemExit("could not uniquely locate ConnectivityUnitTestsLib")
    path.write_text(text[:start].rstrip() + "\n")
    print("removed ConnectivityUnitTestsLib and dependent test modules")
PY

dns_tests_file="$aosp_root/packages/modules/DnsResolver/tests/Android.bp"
python3 - "$dns_tests_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()

def remove_cc_test(name: str, value: str) -> str:
    marker = f'name: "{name}"'
    if marker not in value:
        return value
    marker_at = value.index(marker)
    start = value.rfind("cc_test {", 0, marker_at)
    if start < 0:
        raise SystemExit(f"could not locate cc_test for {name}")
    depth = 0
    end = None
    for index in range(start, len(value)):
        if value[index] == "{":
            depth += 1
        elif value[index] == "}":
            depth -= 1
            if depth == 0:
                end = index + 1
                break
    if end is None or marker not in value[start:end]:
        raise SystemExit(f"could not parse cc_test for {name}")
    while end < len(value) and value[end] == "\n":
        end += 1
    return value[:start] + value[end:]

updated = text
for module in ("resolv_stats_test_utils_test", "doh_ffi_test", "resolv_integration_test"):
    updated = remove_cc_test(module, updated)
if updated != text:
    path.write_text(updated)
    print("removed DnsResolver non-fuzzer cc_test modules")
else:
    print("DnsResolver cc_test patch is already applied")
PY

connectivity_common_file="$aosp_root/packages/modules/Connectivity/tests/common/Android.bp"
python3 - "$connectivity_common_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
marker = "// Combine Connectivity, NetworkStack and Tethering jarjar rules for coverage target."
if marker not in text:
    print("ConnectivityCoverageTests patch is already applied")
else:
    path.write_text(text[:text.index(marker)].rstrip() + "\n")
    print("removed Connectivity coverage test aggregation")
PY

connectivity_testutils_file="$aosp_root/packages/modules/Connectivity/staticlibs/testutils/Android.bp"
for cronet_build_file in \
  "$aosp_root/external/cronet/stable/Android.bp" \
  "$aosp_root/external/cronet/tot/Android.bp"; do
  python3 - "$cronet_build_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = 'build = ["Android.extras.bp"]'
disabled = "build = []"
if original in text and disabled not in text:
    print(f"{path}: extras graph is already restored")
elif text.count(disabled) == 1:
    path.write_text(text.replace(disabled, original))
    print(f"{path}: restored Android.extras.bp")
else:
    raise SystemExit(f"could not uniquely restore Android.extras.bp in {path}")
PY
done

python3 - "$aosp_root" <<'PY'
from pathlib import Path
import re
import sys

root = Path(sys.argv[1])
targets = (
    (
        "external/cronet/tot/components/cronet/android/Android.bp",
        "cc_library_shared",
        "tot_cronet_components_cronet_android_cronet_tests__testing",
    ),
    (
        "external/cronet/stable/components/cronet/android/Android.bp",
        "cc_library_shared",
        "stable_cronet_components_cronet_android_cronet_tests__testing",
    ),
    (
        "external/cronet/tot/Android.bp",
        "cc_library_shared",
        "tot_cronet_components_cronet_android_cronet_unittests_android__library__testing",
    ),
    (
        "external/cronet/stable/Android.bp",
        "cc_library_shared",
        "stable_cronet_components_cronet_android_cronet_unittests_android__library__testing",
    ),
    (
        "external/cronet/tot/net/Android.bp",
        "cc_library_shared",
        "tot_cronet_net_net_unittests__library__testing",
    ),
    (
        "external/cronet/stable/net/Android.bp",
        "cc_library_shared",
        "stable_cronet_net_net_unittests__library__testing",
    ),
    (
        "external/cronet/Android.bp",
        "android_test_helper_app",
        "cronet_tester_app",
    ),
    (
        "external/cronet/Android.bp",
        "android_test_helper_app",
        "stable_cronet_tester_app",
    ),
    (
        "external/cronet/Android.bp",
        "android_test_helper_app",
        "cronet_net_tester_app",
    ),
    (
        "external/cronet/Android.bp",
        "android_test_helper_app",
        "stable_cronet_net_tester_app",
    ),
    (
        "external/cronet/Android.bp",
        "android_test",
        "NetHttpCoverageTests",
    ),
    (
        "build/make/tools/aconfig/aconfig_storage_file/Android.bp",
        "rust_test_host",
        "aconfig_storage_file.test",
    ),
    (
        "build/make/tools/aconfig/aconfig_storage_file/Android.bp",
        "rust_test_host",
        "aconfig_storage_file.test.v4_enabled",
    ),
    (
        "build/make/tools/releasetools/Android.bp",
        "python_test_host",
        "releasetools_test",
    ),
    (
        "frameworks/base/libs/androidfw/Android.bp",
        "cc_test",
        "libandroidfw_tests",
    ),
    (
        "frameworks/base/libs/androidfw/Android.bp",
        "cc_benchmark",
        "libandroidfw_benchmarks",
    ),
    (
        "packages/modules/Virtualization/libs/vbmeta/Android.bp",
        "rust_test_host",
        "libvbmeta_rust.test",
    ),
    (
        "art/test/Android.bp",
        "art_cc_test",
        "ArtGtestsTargetInstallApex",
    ),
    (
        "art/test/Android.bp",
        "art_cc_test",
        "ArtGtestsTargetChroot",
    ),
    (
        "art/test/Android.bp",
        "cc_genrule",
        "art-test-target-chroot",
    ),
    (
        "art/test/Android.bp",
        "phony",
        "art_test_target_gtest_dependencies",
    ),
    (
        "art/test/Android.bp",
        "phony",
        "art_test_target_run_test_dependencies",
    ),
    (
        "art/test/Android.bp",
        "cc_genrule",
        "art-test-target-runner",
    ),
    (
        "art/test/Android.bp",
        "cc_genrule",
        "art-test-target-zip",
    ),
    (
        "art/test/Android.bp",
        "art_cc_test",
        "art-test-target",
    ),
    (
        "build/make/tools/aconfig/aconfig_storage_read_api/Android.bp",
        "rust_test_host",
        "aconfig_storage_read_api.test",
    ),
    (
        "external/kotlinx.serialization/Android.bp",
        "java_test",
        "kotlinx_serialization_core_test",
    ),
    (
        "art/test/Android.bp",
        "filegroup",
        "art-gtest-jars",
    ),
    (
        "build/make/tools/aconfig/aconfig_storage_write_api/Android.bp",
        "rust_test_host",
        "aconfig_storage_write_api.test",
    ),
    (
        "packages/modules/Connectivity/bpf/netd/Android.bp",
        "cc_test",
        "netd_updatable_unit_test",
    ),
    (
        "packages/modules/Connectivity/bpf/tests/mts/Android.bp",
        "cc_test",
        "bpf_existence_test",
    ),
    (
        "packages/modules/Connectivity/service/native/libs/libeventpolling/Android.bp",
        "cc_test",
        "libeventpolling_test",
    ),
    (
        "packages/modules/Connectivity/service-t/native/libs/libnetworkstats/Android.bp",
        "cc_test",
        "libnetworkstats_test",
    ),
    (
        "packages/modules/Connectivity/tests/native/connectivity_native_test/Android.bp",
        "cc_test",
        "connectivity_native_test",
    ),
    (
        "bionic/linker/Android.bp",
        "cc_fuzz",
        "ElfReader_fuzzer",
    ),
    (
        "system/tools/aidl/Android.bp",
        "java_test",
        "aidl_test_java_client",
    ),
    (
        "system/tools/aidl/Android.bp",
        "java_test",
        "aidl_test_java_service",
    ),
    (
        "system/tools/aidl/Android.bp",
        "java_test",
        "aidl_test_java_client_sdk29",
    ),
    (
        "system/tools/aidl/Android.bp",
        "java_test",
        "aidl_test_java_service_sdk29",
    ),
    (
        "system/tools/aidl/Android.bp",
        "java_test",
        "aidl_test_java_client_sdk1",
    ),
    (
        "system/tools/aidl/Android.bp",
        "java_test",
        "aidl_test_java_service_sdk1",
    ),
    (
        "system/tools/aidl/Android.bp",
        "java_test",
        "aidl_test_java_client_permission",
    ),
    (
        "system/tools/aidl/Android.bp",
        "java_test",
        "aidl_test_java_service_permission",
    ),
    (
        "cts/apps/CtsVerifierHomeApp/Android.bp",
        "android_test_helper_app",
        "CtsVerifierHomeApp",
    ),
    (
        "system/apex/apexd/Android.bp",
        "cc_test",
        "ApexTestCases",
    ),
    (
        "system/tools/aidl/Android.bp",
        "python_test_host",
        "aidl_integration_test",
    ),
    (
        "cts/libs/install/Android.bp",
        "java_library",
        "cts-install-lib-java",
    ),
    (
        "cts/libs/install/Android.bp",
        "android_library",
        "cts-install-lib",
    ),
    (
        "packages/modules/Virtualization/android/virtmgr/Android.bp",
        "rust_test",
        "virtualizationmanager_device_test",
    ),
    (
        "hardware/interfaces/automotive/vehicle/2.0/default/Android.bp",
        "cc_test",
        "android.hardware.automotive.vehicle@2.0-default-impl-unit-tests",
    ),
    (
        "system/apex/apexd/Android.bp",
        "java_genrule",
        "gen_manifest_mismatch_apex",
    ),
    (
        "system/apex/apexd/Android.bp",
        "java_genrule",
        "gen_corrupt_superblock_apex",
    ),
    (
        "system/apex/apexd/Android.bp",
        "java_genrule",
        "gen_corrupt_apex",
    ),
    (
        "system/apex/apexd/Android.bp",
        "java_genrule",
        "apex.apexd_test_digest",
    ),
    (
        "system/apex/apexd/Android.bp",
        "java_genrule",
        "apex.apexd_test_f2fs_digest",
    ),
    (
        "system/apex/apexd/Android.bp",
        "java_genrule",
        "apex.apexd_test_erofs_digest",
    ),
    (
        "system/apex/apexd/Android.bp",
        "java_genrule",
        "gen_key_mismatch_apex",
    ),
    (
        "system/apex/apexd/Android.bp",
        "java_genrule",
        "gen_key_mismatch_apex_v2",
    ),
    (
        "system/apex/apexd/Android.bp",
        "java_genrule",
        "gen_manifest_mismatch_rebootless_apex",
    ),
    (
        "system/apex/apexd/Android.bp",
        "java_genrule",
        "gen_corrupt_rebootless_apex",
    ),
    (
        "system/apex/apexd/Android.bp",
        "cc_test",
        "ApexServiceTestCases",
    ),
    (
        "system/apex/apexd/Android.bp",
        "cc_benchmark",
        "ApexBenchmark",
    ),
    (
        "system/apex/apexd/Android.bp",
        "genrule",
        "gen_apexd_test_mount_empty_erofs_image",
    ),
    (
        "system/apex/apexd/Android.bp",
        "prebuilt_etc",
        "apexd_test_mount_empty_erofs_image",
    ),
    (
        "system/apex/apexer/Android.bp",
        "python_test_host",
        "apexer_test",
    ),
    (
        "system/apex/apexer/Android.bp",
        "genrule_defaults",
        "apexer_test_host_tools_list",
    ),
    (
        "system/apex/apexer/Android.bp",
        "genrule",
        "apexer_test_host_tools",
    ),
    (
        "system/apex/tools/Android.bp",
        "python_test_host",
        "apex_compression_test",
    ),
    (
        "packages/modules/Virtualization/libs/apexutil/Android.bp",
        "rust_test",
        "libapexutil_rust.test",
    ),
    (
        "tools/mainline/train_build/Android.bp",
        "python_library_host",
        "apexer_test_host_tools_in_subpackage",
    ),
    (
        "tools/mainline/train_build/Android.bp",
        "python_test_host",
        "trim_action_test",
    ),
    (
        "tools/mainline/train_build/Android.bp",
        "python_test_host",
        "versioning_action_test",
    ),
    (
        "frameworks/base/packages/CtsShim/build/Android.bp",
        "android_app",
        "CtsShimAddApkToApexDiffCert",
    ),
)


def remove_module(value: str, module_type: str, name: str) -> str:
    module_name = f'name: "{name}"'
    if module_name not in value:
        return value
    if value.count(module_name) != 1:
        raise SystemExit(f"could not uniquely locate {name}")

    marker = value.index(module_name)
    declaration = re.compile(
        rf"(?m)^{re.escape(module_type)} \{{\s*$"
    )
    starts = list(declaration.finditer(value[:marker]))
    if not starts:
        raise SystemExit(f"could not locate {module_type} for {name}")
    start = starts[-1].start()

    depth = 0
    quote = False
    escaped = False
    line_comment = False
    block_comment = False
    end = None
    for index in range(start, len(value)):
        char = value[index]
        next_char = value[index + 1] if index + 1 < len(value) else ""
        if line_comment:
            if char == "\n":
                line_comment = False
            continue
        if block_comment:
            if char == "*" and next_char == "/":
                block_comment = False
            continue
        if quote:
            if escaped:
                escaped = False
            elif char == "\\":
                escaped = True
            elif char == '"':
                quote = False
            continue
        if char == "/" and next_char == "/":
            line_comment = True
        elif char == "/" and next_char == "*":
            block_comment = True
        elif char == '"':
            quote = True
        elif char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                end = index + 1
                break

    if end is None or module_name not in value[start:end]:
        raise SystemExit(f"could not parse {module_type} for {name}")
    while end < len(value) and value[end] == "\n":
        end += 1
    return value[:start] + value[end:]


removed = []
for relative, module_type, module in targets:
    path = root / relative
    text = path.read_text()
    updated = remove_module(text, module_type, module)
    if updated != text:
        path.write_text(updated)
        removed.append(module)

bluetooth_file = root / "hardware/interfaces/bluetooth/bluetooth_hal/Android.bp"
bluetooth_text = bluetooth_file.read_text()
bluetooth_tests = re.findall(
    r'(?ms)^cc_test \{(?P<body>.*?)^\}',
    bluetooth_text,
)
bluetooth_modules = []
for block in bluetooth_tests:
    names = re.findall(r'\bname:\s*"([^"]+)"', block)
    if len(names) != 1:
        raise SystemExit("could not uniquely locate Bluetooth HAL test name")
    bluetooth_modules.append(names[0])

updated = bluetooth_text
for module in bluetooth_modules:
    updated = remove_module(updated, "cc_test", module)
if updated != bluetooth_text:
    bluetooth_file.write_text(updated)
    removed.extend(bluetooth_modules)

if removed:
    print("removed AOSP test modules: " + ", ".join(removed))
else:
    print("AOSP test module patch is already applied")
PY

python3 - "$connectivity_testutils_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = '''    defaults: [
        "framework-connectivity-test-defaults",
    ],
'''
if original not in text:
    print("Connectivity net-test-utils default patch is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, ""))
    print("removed Connectivity net-test-utils missing defaults")
else:
    raise SystemExit("could not uniquely locate Connectivity net-test-utils defaults")
PY

lshal_file="$aosp_root/frameworks/native/cmds/lshal/Android.bp"
python3 - "$lshal_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
module_name = 'name: "lshal_test"'
if module_name not in text:
    print("lshal_test patch is already applied")
else:
    marker = text.index(module_name)
    start = text.rfind("cc_test {", 0, marker)
    if module_name not in text[start:]:
        raise SystemExit("could not uniquely locate lshal_test")
    path.write_text(text[:start].rstrip() + "\n")
    print("removed lshal_test module")
PY

fdtrack_file="$aosp_root/bionic/libfdtrack/Android.bp"
python3 - "$fdtrack_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
module_name = 'name: "fdtrack_test"'
if module_name not in text:
    print("fdtrack_test patch is already applied")
else:
    marker = text.index(module_name)
    start = text.rfind("cc_test {", 0, marker)
    end = text.index("\n}\n\ngenrule", start) + 2
    if module_name not in text[start:end]:
        raise SystemExit("could not uniquely locate fdtrack_test")
    path.write_text(text[:start] + text[end:])
    print("removed fdtrack_test module")
PY

art_runtime_file="$aosp_root/art/runtime/Android.bp"
python3 - "$art_runtime_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
module_name = 'name: "art_runtime_tests"'
if module_name not in text:
    print("art_runtime_tests patch is already applied")
else:
    marker = text.index(module_name)
    start = text.rfind("art_cc_test {", 0, marker)
    depth = 0
    end = None
    for index in range(start, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                end = index + 1
                break
    if end is None or module_name not in text[start:end]:
        raise SystemExit("could not uniquely locate art_runtime_tests")
    while end < len(text) and text[end] == "\n":
        end += 1
    path.write_text(text[:start] + text[end:])
    print("removed bundled art_runtime_tests module")
PY

art_apex_file="$aosp_root/art/build/apex/Android.bp"
python3 - "$art_apex_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
module_name = 'name: "com.android.art.testing"'
if module_name not in text:
    print("com.android.art.testing patch is already applied")
else:
    marker = text.index(module_name)
    start = text.rfind("apex_test {", 0, marker)
    depth = 0
    end = None
    for index in range(start, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                end = index + 1
                break
    if end is None or module_name not in text[start:end]:
        raise SystemExit("could not uniquely locate com.android.art.testing")
    while end < len(text) and text[end] == "\n":
        end += 1
    path.write_text(text[:start] + text[end:])
    print("removed com.android.art.testing apex_test module")
PY

python3 - "$art_apex_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()

def remove_named_module(value: str, module_type: str, name: str) -> str:
    module_name = f'name: "{name}"'
    if module_name not in value:
        return value
    marker = value.index(module_name)
    start = value.rfind(module_type + " {", 0, marker)
    depth = 0
    end = None
    for index in range(start, len(value)):
        if value[index] == "{":
            depth += 1
        elif value[index] == "}":
            depth -= 1
            if depth == 0:
                end = index + 1
                break
    if end is None or module_name not in value[start:end]:
        raise SystemExit(f"could not uniquely locate {name}")
    while end < len(value) and value[end] == "\n":
        end += 1
    return value[:start] + value[end:]

updated = text
for module_type, name in (
    ("java_genrule", "art-check-testing-apex-gen"),
    ("cc_prebuilt_binary", "art-check-testing-apex-gen-fakebin"),
):
    updated = remove_named_module(updated, module_type, name)
if updated != text:
    path.write_text(updated)
    print("removed ART testing APEX checker modules")
else:
    print("ART testing APEX checker patch is already applied")
PY

python3 - "$art_runtime_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
module_name = 'name: "art_standalone_runtime_tests"'
if module_name not in text:
    print("art_standalone_runtime_tests patch is already applied")
else:
    marker = text.index(module_name)
    start = text.rfind("art_cc_test {", 0, marker)
    depth = 0
    end = None
    for index in range(start, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                end = index + 1
                break
    if end is None or module_name not in text[start:end]:
        raise SystemExit("could not uniquely locate art_standalone_runtime_tests")
    while end < len(text) and text[end] == "\n":
        end += 1
    path.write_text(text[:start] + text[end:])
    print("removed art_standalone_runtime_tests module")
PY

cuttlefish_config_utils_file="$aosp_root/device/google/cuttlefish/host/libs/config/config_utils.cpp"
python3 - "$cuttlefish_config_utils_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = '''bool HostSupportsQemuCli() {
  static bool supported =
#ifdef __linux__
      InSandbox() ||
'''
patched = '''bool HostSupportsQemuCli() {
  static bool supported =
#ifdef __linux__
      StringFromEnv("WSA_ALLOW_AOSP_CUTTLEFISH_HOST", "") == "1" ||
      InSandbox() ||
'''
if patched in text:
    print("Cuttlefish host package capability override is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, patched))
    print("applied Cuttlefish host package capability override")
else:
    raise SystemExit("could not uniquely locate HostSupportsQemuCli")
PY

cuttlefish_files_file="$aosp_root/device/google/cuttlefish/common/libs/utils/files.cpp"
python3 - "$cuttlefish_files_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = '''Result<void> ChangeGroup(const std::string& path,
                         const std::string& group_name) {
  auto groupId = GroupIdFromName(group_name);
'''
patched = '''Result<void> ChangeGroup(const std::string& path,
                         const std::string& group_name) {
  const char* allow_aosp_host =
      std::getenv("WSA_ALLOW_AOSP_CUTTLEFISH_HOST");
  if (group_name == "cvdnetwork" && allow_aosp_host != nullptr &&
      std::string(allow_aosp_host) == "1") {
    return {};
  }
  auto groupId = GroupIdFromName(group_name);
'''
if patched in text:
    print("Cuttlefish cvdnetwork ownership override is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, patched))
    print("applied Cuttlefish cvdnetwork ownership override")
else:
    raise SystemExit("could not uniquely locate ChangeGroup")
PY

cuttlefish_host_config_file="$aosp_root/device/google/cuttlefish/host/libs/vm_manager/host_configuration.cpp"
python3 - "$cuttlefish_host_config_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
include = "#include <string>\n"
patched_include = "#include <cstdlib>\n#include <string>\n"
if patched_include in text:
    pass
elif text.count(include) == 1:
    text = text.replace(include, patched_include)
else:
    raise SystemExit("could not uniquely locate host_configuration includes")

original = '  auto in_cvdnetwork = UserInGroup("cvdnetwork", config_commands);\n'
patched = '''  const char* allow_aosp_host =
      std::getenv("WSA_ALLOW_AOSP_CUTTLEFISH_HOST");
  const bool skip_cvdnetwork_group =
      allow_aosp_host != nullptr &&
      std::string(allow_aosp_host) == "1";
  auto in_cvdnetwork = skip_cvdnetwork_group ||
                       UserInGroup("cvdnetwork", config_commands);
'''
if patched in text:
    print("Cuttlefish cvdnetwork membership override is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, patched))
    print("applied Cuttlefish cvdnetwork membership override")
else:
    if patched_include in path.read_text():
        path.write_text(text)
    raise SystemExit("could not uniquely locate cvdnetwork membership check")
PY

cuttlefish_validate_file="$aosp_root/device/google/cuttlefish/host/commands/run_cvd/validate.cpp"
python3 - "$cuttlefish_validate_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = '''Result<void> ValidateTapDevices(
    const CuttlefishConfig::InstanceSpecific& instance) {
  CF_EXPECT(
'''
patched = '''Result<void> ValidateTapDevices(
    const CuttlefishConfig::InstanceSpecific& instance) {
  if (!instance.enable_tap_devices()) {
    return {};
  }
  CF_EXPECT(
'''
if patched in text:
    print("Cuttlefish no-TAP validation guard is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, patched))
    print("applied Cuttlefish no-TAP validation guard")
else:
    raise SystemExit("could not uniquely locate ValidateTapDevices")
PY

activity_manager_file="$aosp_root/frameworks/base/services/core/java/com/android/server/am/ActivityManagerService.java"
python3 - "$activity_manager_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = """        // Bail early if not published yet
        final DropBoxManager dbox;
"""
patched = """        // Bail early if not published yet
        if (ServiceManager.checkService(Context.DROPBOX_SERVICE) == null) {
            return;
        }
        final DropBoxManager dbox;
"""
if patched in text:
    print("DropBox boot-time service guard is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, patched))
    print("applied DropBox boot-time service guard")
else:
    raise SystemExit("could not uniquely locate DropBox boot-time service lookup")
PY

cpu_monitor_file="$aosp_root/frameworks/base/services/core/java/com/android/server/cpu/CpuMonitorService.java"
python3 - "$cpu_monitor_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = '            Slogf.wtf(TAG, "Failed to initialize CPU info reader.'
patched = '            Slogf.w(TAG, "Failed to initialize CPU info reader.'
if patched in text:
    print("virtual CPU monitor fallback is already applied")
elif text.count(original) == 1:
    path.write_text(text.replace(original, patched))
    print("applied non-fatal virtual CPU monitor fallback")
else:
    raise SystemExit("could not uniquely locate CPU monitor initialization failure")
PY

test_suites_file="$aosp_root/build/soong/test_suites/test_suites.go"
python3 - "$test_suites_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
original = "func generateCtsCoverageReports(ctx android.SingletonContext, allTestSuiteSrcs map[string]android.Paths) {\n"
guard = original + "\tif ctx.Config().AllowMissingDependencies() {\n\t\treturn\n\t}\n"
if guard in text:
    pass
elif text.count(original) == 1:
    path.write_text(text.replace(original, guard))
    text = path.read_text()
else:
    raise SystemExit("could not uniquely locate generateCtsCoverageReports")

required_inputs = '''\tfor _, moduleName := range apiXmlModules {
\t\tapiXmlFiles = append(apiXmlFiles, foundApiXmlFiles[moduleName])
\t}
'''
guarded_inputs = '''\tfor _, moduleName := range apiXmlModules {
\t\tif foundApiXmlFiles[moduleName] == nil {
\t\t\treturn
\t\t}
\t\tapiXmlFiles = append(apiXmlFiles, foundApiXmlFiles[moduleName])
\t}
\t_, hasCtsApiMapFile := allApiMapFile["cts"]
\t_, hasCtsVHostApiMapFile := allApiMapFile["cts-v-host"]
\tif ctsVerifierApiMapFile == nil ||
\t\t!hasCtsApiMapFile ||
\t\t!hasCtsVHostApiMapFile ||
\t\ttestSuiteOutput["cts"] == nil ||
\t\ttestSuiteOutput["cts-v-host"] == nil {
\t\treturn
\t}
'''
legacy_guarded_inputs = guarded_inputs.replace(
    '\t_, hasCtsApiMapFile := allApiMapFile["cts"]\n'
    '\t_, hasCtsVHostApiMapFile := allApiMapFile["cts-v-host"]\n',
    "",
).replace(
    '\t\t!hasCtsApiMapFile ||\n'
    '\t\t!hasCtsVHostApiMapFile ||\n',
    '\t\tallApiMapFile["cts"] == nil ||\n'
    '\t\tallApiMapFile["cts-v-host"] == nil ||\n',
)
if guarded_inputs in text:
    print("testsuites pruned-input guards are already applied")
elif legacy_guarded_inputs in text:
    path.write_text(text.replace(legacy_guarded_inputs, guarded_inputs))
    print("updated testsuites pruned-input guards")
elif text.count(required_inputs) == 1:
    path.write_text(text.replace(required_inputs, guarded_inputs))
    print("applied testsuites pruned-input guards")
else:
    raise SystemExit("could not uniquely locate CTS coverage report inputs")
PY

hyperv_init_devices_file="$aosp_root/system/core/init/devices.cpp"
python3 - "$hyperv_init_devices_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
helper_marker = """static bool IsHyperVBlockDevicePath(const std::string& path) {
    return StartsWith(path, "/devices/LNXSYSTM:00/LNXSYBUS:00/");
}
"""
helper_anchor = "BlockDeviceInfo DeviceHandler::GetBlockDeviceInfo(const std::string& uevent_path) const {"

original_classification = """    } else if (FindPlatformDevice(uevent_path, &info.str)) {
        info.type = "platform";
"""
patched_classification = """    } else if (IsHyperVBlockDevicePath(uevent_path) &&
               FindScsiDevice(uevent_path, &info.str)) {
        info.type = "scsi";
    } else if (FindPlatformDevice(uevent_path, &info.str)) {
        info.type = "platform";
"""

original_global_link = """        if (info.is_boot_device) {
            links.emplace_back("/dev/block/by-name/" + partition_name_sanitized);
        }
"""
patched_global_link = """        if (info.is_boot_device || IsHyperVBlockDevicePath(uevent.path)) {
            links.emplace_back("/dev/block/by-name/" + partition_name_sanitized);
        }
"""

original_fallback_link = """    } else if (info.is_boot_device) {
        // If we don't have a partition name but we are a partition on a boot device, create a
"""
patched_fallback_link = """    } else if (info.is_boot_device || IsHyperVBlockDevicePath(uevent.path)) {
        // If we don't have a partition name but we are a partition on a boot device, create a
"""

updated = text
if helper_marker not in updated:
    if updated.count(helper_anchor) != 1:
        raise SystemExit("could not uniquely locate Hyper-V init device helper anchor")
    updated = updated.replace(
        helper_anchor,
        helper_marker + "\n" + helper_anchor,
        1,
    )

if patched_classification not in updated:
    if updated.count(original_classification) != 1:
        raise SystemExit("could not uniquely locate Hyper-V SCSI classification")
    updated = updated.replace(original_classification, patched_classification, 1)

if patched_global_link not in updated:
    if updated.count(original_global_link) != 1:
        raise SystemExit("could not uniquely locate Hyper-V global by-name link")
    updated = updated.replace(original_global_link, patched_global_link, 1)

if patched_fallback_link not in updated:
    if updated.count(original_fallback_link) != 1:
        raise SystemExit("could not uniquely locate Hyper-V fallback by-name link")
    updated = updated.replace(original_fallback_link, patched_fallback_link, 1)

if updated != text:
    path.write_text(updated)
    print("applied Hyper-V SCSI by-name device patch")
else:
    print("Hyper-V SCSI by-name device patch is already applied")
PY

gfxstream_rt_file="$aosp_root/external/mesa3d/src/gfxstream/guest/vulkan_enc/ResourceTracker.cpp"
if [[ -f "$gfxstream_rt_file" ]]; then
python3 - "$gfxstream_rt_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()

inc_orig = "#include <random>\n"
inc_patched = "#include <mutex>\n#include <random>\n"
if inc_patched not in text:
    if text.count(inc_orig) != 1:
        raise SystemExit("could not locate #include <random> in ResourceTracker.cpp")
    text = text.replace(inc_orig, inc_patched, 1)

orig = """    if (mHostDeviceExtensions.empty()) {
        uint32_t hostPropCount = 0;
        enc->vkEnumerateDeviceExtensionProperties(physdev, nullptr, &hostPropCount, nullptr,
                                                  true /* do lock */);
        mHostDeviceExtensions.resize(hostPropCount);

        VkResult hostRes = enc->vkEnumerateDeviceExtensionProperties(
            physdev, nullptr, &hostPropCount, mHostDeviceExtensions.data(), true /* do lock */);

        if (hostRes != VK_SUCCESS) {
            return hostRes;
        }
    }"""

patched = """    {
        static std::mutex sHostDeviceExtMutex;
        std::lock_guard<std::mutex> hostExtLock(sHostDeviceExtMutex);
        if (mHostDeviceExtensions.empty()) {
            uint32_t hostPropCount = 0;
            VkResult countRes = enc->vkEnumerateDeviceExtensionProperties(
                physdev, nullptr, &hostPropCount, nullptr, true /* do lock */);
            if (countRes != VK_SUCCESS) {
                return countRes;
            }
            std::vector<VkExtensionProperties> hostExts(hostPropCount);

            VkResult hostRes = enc->vkEnumerateDeviceExtensionProperties(
                physdev, nullptr, &hostPropCount, hostExts.data(), true /* do lock */);

            if (hostRes != VK_SUCCESS && hostRes != VK_INCOMPLETE) {
                return hostRes;
            }
            hostExts.resize(hostPropCount);
            mHostDeviceExtensions = std::move(hostExts);
        }
    }"""

if patched in text:
    print("gfxstream ResourceTracker mHostDeviceExtensions race fix is already applied")
elif text.count(orig) == 1:
    path.write_text(text.replace(orig, patched, 1))
    print("applied gfxstream ResourceTracker mHostDeviceExtensions race fix")
else:
    raise SystemExit("could not uniquely locate mHostDeviceExtensions init in ResourceTracker.cpp")
PY
fi

hwc3_drm_display="$aosp_root/device/generic/goldfish/hals/hwc3/DrmDisplay.cpp"
if [[ -f "$hwc3_drm_display" ]]; then
python3 - "$hwc3_drm_display" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
orig = """    const bool oldConnected = mConnector->isConnected();
    mConnector->update(drmFd);
    const bool newConnected = mConnector->isConnected();

    // Likely a modification from the host:
    if (oldConnected && newConnected) {
        if (!onDisconnect(drmFd)) {
            ALOGE("%s: display:%" PRIu32 " failed to disconnect.", __FUNCTION__, mId);
        }
        if (!onConnect(drmFd)) {
            ALOGE("%s: display:%" PRIu32 " failed to connect.", __FUNCTION__, mId);
        }
        return DrmHotplugChange::kNoChange;
    }"""

patched = """    const bool oldConnected = mConnector->isConnected();
    const uint32_t oldW = oldConnected ? mConnector->getWidth() : 0;
    const uint32_t oldH = oldConnected ? mConnector->getHeight() : 0;
    const uint32_t oldDpiX = oldConnected ? mConnector->getDpiX() : 0;
    const uint32_t oldDpiY = oldConnected ? mConnector->getDpiY() : 0;
    const uint32_t oldRr = oldConnected ? mConnector->getRefreshRateUint() : 0;
    mConnector->update(drmFd);
    const bool newConnected = mConnector->isConnected();

    // Likely a modification from the host (resize / DPI / refresh-rate change):
    if (oldConnected && newConnected) {
        const bool modeChanged =
            (oldW != mConnector->getWidth()) || (oldH != mConnector->getHeight()) ||
            (oldDpiX != mConnector->getDpiX()) || (oldDpiY != mConnector->getDpiY()) ||
            (oldRr != mConnector->getRefreshRateUint());
        if (!modeChanged) {
            return DrmHotplugChange::kNoChange;
        }
        if (!onDisconnect(drmFd)) {
            ALOGE("%s: display:%" PRIu32 " failed to disconnect.", __FUNCTION__, mId);
        }
        if (!onConnect(drmFd)) {
            ALOGE("%s: display:%" PRIu32 " failed to connect.", __FUNCTION__, mId);
        }
        return DrmHotplugChange::kConnected;
    }"""

if patched in text:
    print("ranchu HWC3 DrmDisplay in-place resize hotplug patch is already applied")
elif text.count(orig) == 1:
    path.write_text(text.replace(orig, patched, 1))
    print("applied ranchu HWC3 DrmDisplay in-place resize hotplug patch")
else:
    raise SystemExit("could not uniquely locate checkAndHandleHotplug in DrmDisplay.cpp")
PY
fi

hwc3_composer_client="$aosp_root/device/generic/goldfish/hals/hwc3/ComposerClient.cpp"
if [[ -f "$hwc3_composer_client" ]]; then
python3 - "$hwc3_composer_client" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
orig = """        {
            std::lock_guard<std::mutex> lock(mDisplaysMutex);
            createDisplayLocked(displayId, configId, configs);
        }"""

patched = """        {
            std::lock_guard<std::mutex> lock(mDisplaysMutex);
            auto it = mDisplays.find(displayId);
            if (it != mDisplays.end()) {
                it->second->updateParameters(width, height, dpiX, dpiY, refreshRateHz, std::nullopt);
            } else {
                createDisplayLocked(displayId, configId, configs);
            }
        }"""

if patched in text:
    print("ranchu HWC3 ComposerClient reconnect resize patch is already applied")
elif text.count(orig) == 1:
    path.write_text(text.replace(orig, patched, 1))
    print("applied ranchu HWC3 ComposerClient reconnect resize patch")
else:
    raise SystemExit("could not uniquely locate createDisplayLocked in ComposerClient.cpp")
PY
fi

local_media_mgr="$aosp_root/frameworks/base/packages/SettingsLib/src/com/android/settingslib/media/LocalMediaManager.java"
if [[ -f "$local_media_mgr" ]]; then
python3 - "$local_media_mgr" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
orig_ctor = """        if (mLocalBluetoothManager == null) {
            Log.e(TAG, "Bluetooth is not supported on this device");
            return;
        }"""
patched_ctor = """        if (mLocalBluetoothManager == null) {
            Log.i(TAG, "Bluetooth is not supported on this device; initializing InfoMediaManager without Bluetooth");
        }"""

orig_reg = """            if (wasEmpty) {
                mInfoMediaManager.registerCallback(mMediaDeviceCallback);
            }"""
patched_reg = """            if (wasEmpty && mInfoMediaManager != null) {
                mInfoMediaManager.registerCallback(mMediaDeviceCallback);
            }"""

orig_unreg = """        if (mCallbacks.remove(callback) && mCallbacks.isEmpty()) {
            mInfoMediaManager.unregisterCallback(mMediaDeviceCallback);"""
patched_unreg = """        if (mCallbacks.remove(callback) && mCallbacks.isEmpty() && mInfoMediaManager != null) {
            mInfoMediaManager.unregisterCallback(mMediaDeviceCallback);"""

orig_start = """    public void startScan() {
        mInfoMediaManager.startScan();
    }"""
patched_start = """    public void startScan() {
        if (mInfoMediaManager != null) {
            mInfoMediaManager.startScan();
        }
    }"""

orig_stop = """    public void stopScan() {
        mInfoMediaManager.stopScan();
    }"""
patched_stop = """    public void stopScan() {
        if (mInfoMediaManager != null) {
            mInfoMediaManager.stopScan();
        }
    }"""

updated = text
for label, orig, patched in (
    ("ctor", orig_ctor, patched_ctor),
    ("registerCallback", orig_reg, patched_reg),
    ("unregisterCallback", orig_unreg, patched_unreg),
    ("startScan", orig_start, patched_start),
    ("stopScan", orig_stop, patched_stop),
):
    if patched not in updated:
        if updated.count(orig) != 1:
            raise SystemExit(f"could not uniquely locate {label} in LocalMediaManager.java")
        updated = updated.replace(orig, patched, 1)

if updated != text:
    path.write_text(updated)
    print("applied SettingsLib LocalMediaManager Bluetooth-less InfoMediaManager patch")
else:
    print("SettingsLib LocalMediaManager Bluetooth-less InfoMediaManager patch is already applied")
PY
fi

audio_switch_ctrl="$aosp_root/packages/apps/Settings/src/com/android/settings/sound/AudioSwitchPreferenceController.java"
if [[ -f "$audio_switch_ctrl" ]]; then
python3 - "$audio_switch_ctrl" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()

replacements = [
    (
        "getConnectedHfpDevices",
        """    protected List<BluetoothDevice> getConnectedHfpDevices() {
        final List<BluetoothDevice> connectedDevices = new ArrayList<>();
        final HeadsetProfile hfpProfile = mProfileManager.getHeadsetProfile();""",
        """    protected List<BluetoothDevice> getConnectedHfpDevices() {
        final List<BluetoothDevice> connectedDevices = new ArrayList<>();
        if (mProfileManager == null) {
            return connectedDevices;
        }
        final HeadsetProfile hfpProfile = mProfileManager.getHeadsetProfile();""",
    ),
    (
        "getConnectedA2dpDevices",
        """    protected List<BluetoothDevice> getConnectedA2dpDevices() {
        final A2dpProfile a2dpProfile = mProfileManager.getA2dpProfile();""",
        """    protected List<BluetoothDevice> getConnectedA2dpDevices() {
        if (mProfileManager == null) {
            return new ArrayList<>();
        }
        final A2dpProfile a2dpProfile = mProfileManager.getA2dpProfile();""",
    ),
    (
        "getConnectedLeAudioDevices",
        """    protected List<BluetoothDevice> getConnectedLeAudioDevices() {
        final List<BluetoothDevice> connectedDevices = new ArrayList<>();
        final LeAudioProfile leAudioProfile = mProfileManager.getLeAudioProfile();""",
        """    protected List<BluetoothDevice> getConnectedLeAudioDevices() {
        final List<BluetoothDevice> connectedDevices = new ArrayList<>();
        if (mProfileManager == null) {
            return connectedDevices;
        }
        final LeAudioProfile leAudioProfile = mProfileManager.getLeAudioProfile();""",
    ),
    (
        "isDeviceInCachedList",
        """    protected boolean isDeviceInCachedList(BluetoothDevice device) {
        Collection<CachedBluetoothDevice> cachedDevices =
                mLocalBluetoothManager.getCachedDeviceManager().getCachedDevicesCopy();""",
        """    protected boolean isDeviceInCachedList(BluetoothDevice device) {
        if (mLocalBluetoothManager == null) {
            return false;
        }
        Collection<CachedBluetoothDevice> cachedDevices =
                mLocalBluetoothManager.getCachedDeviceManager().getCachedDevicesCopy();""",
    ),
    (
        "getConnectedHearingAidDevices",
        """    protected List<BluetoothDevice> getConnectedHearingAidDevices() {
        final List<BluetoothDevice> connectedDevices = new ArrayList<>();
        final HearingAidProfile hapProfile = mProfileManager.getHearingAidProfile();""",
        """    protected List<BluetoothDevice> getConnectedHearingAidDevices() {
        final List<BluetoothDevice> connectedDevices = new ArrayList<>();
        if (mProfileManager == null) {
            return connectedDevices;
        }
        final HearingAidProfile hapProfile = mProfileManager.getHearingAidProfile();""",
    ),
    (
        "findActiveHearingAidDevice",
        """    protected BluetoothDevice findActiveHearingAidDevice() {
        final HearingAidProfile hearingAidProfile = mProfileManager.getHearingAidProfile();""",
        """    protected BluetoothDevice findActiveHearingAidDevice() {
        if (mProfileManager == null) {
            return null;
        }
        final HearingAidProfile hearingAidProfile = mProfileManager.getHearingAidProfile();""",
    ),
    (
        "findActiveLeAudioDevice",
        """    protected BluetoothDevice findActiveLeAudioDevice() {
        final LeAudioProfile leAudioProfile = mProfileManager.getLeAudioProfile();""",
        """    protected BluetoothDevice findActiveLeAudioDevice() {
        if (mProfileManager == null) {
            return null;
        }
        final LeAudioProfile leAudioProfile = mProfileManager.getLeAudioProfile();""",
    ),
]

updated = text
for label, orig, patched in replacements:
    if patched not in updated:
        if updated.count(orig) != 1:
            raise SystemExit(f"could not uniquely locate {label} in AudioSwitchPreferenceController.java")
        updated = updated.replace(orig, patched, 1)

if updated != text:
    path.write_text(updated)
    print("applied Settings AudioSwitchPreferenceController null-Bluetooth guard patch")
else:
    print("Settings AudioSwitchPreferenceController null-Bluetooth guard patch is already applied")
PY
fi

media_out_ctrl="$aosp_root/packages/apps/Settings/src/com/android/settings/sound/MediaOutputPreferenceController.java"
if [[ -f "$media_out_ctrl" ]]; then
python3 - "$media_out_ctrl" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()

replacements = [
    (
        "findActiveDevice",
        """    @Override
    public BluetoothDevice findActiveDevice() {
        BluetoothDevice haActiveDevice = findActiveHearingAidDevice();""",
        """    @Override
    public BluetoothDevice findActiveDevice() {
        if (mProfileManager == null) {
            return null;
        }
        BluetoothDevice haActiveDevice = findActiveHearingAidDevice();""",
    ),
    (
        "findActiveHearingAidDevice",
        """    @Override
    protected BluetoothDevice findActiveHearingAidDevice() {
        final HearingAidProfile hearingAidProfile = mProfileManager.getHearingAidProfile();""",
        """    @Override
    protected BluetoothDevice findActiveHearingAidDevice() {
        if (mProfileManager == null) {
            return null;
        }
        final HearingAidProfile hearingAidProfile = mProfileManager.getHearingAidProfile();""",
    ),
]

updated = text
for label, orig, patched in replacements:
    if patched not in updated:
        if updated.count(orig) != 1:
            raise SystemExit(f"could not uniquely locate {label} in MediaOutputPreferenceController.java")
        updated = updated.replace(orig, patched, 1)

if updated != text:
    path.write_text(updated)
    print("applied Settings MediaOutputPreferenceController null-Bluetooth guard patch")
else:
    print("Settings MediaOutputPreferenceController null-Bluetooth guard patch is already applied")
PY
fi

hfp_out_ctrl="$aosp_root/packages/apps/Settings/src/com/android/settings/sound/HandsFreeProfileOutputPreferenceController.java"
if [[ -f "$hfp_out_ctrl" ]]; then
python3 - "$hfp_out_ctrl" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()

replacements = [
    (
        "setActiveBluetoothDevice",
        """    public void setActiveBluetoothDevice(BluetoothDevice device) {
        if (!Utils.isAudioModeOngoingCall(mContext)) {
            return;
        }""",
        """    public void setActiveBluetoothDevice(BluetoothDevice device) {
        if (!Utils.isAudioModeOngoingCall(mContext) || mProfileManager == null) {
            return;
        }""",
    ),
    (
        "findActiveDevice",
        """    @Override
    public BluetoothDevice findActiveDevice() {
        BluetoothDevice haActiveDevice = findActiveHearingAidDevice();""",
        """    @Override
    public BluetoothDevice findActiveDevice() {
        if (mProfileManager == null) {
            return null;
        }
        BluetoothDevice haActiveDevice = findActiveHearingAidDevice();""",
    ),
]

updated = text
for label, orig, patched in replacements:
    if patched not in updated:
        if updated.count(orig) != 1:
            raise SystemExit(f"could not uniquely locate {label} in HandsFreeProfileOutputPreferenceController.java")
        updated = updated.replace(orig, patched, 1)

if updated != text:
    path.write_text(updated)
    print("applied Settings HandsFreeProfileOutputPreferenceController null-Bluetooth guard patch")
else:
    print("Settings HandsFreeProfileOutputPreferenceController null-Bluetooth guard patch is already applied")
PY
fi

bt_utils_file="$aosp_root/frameworks/base/packages/SettingsLib/src/com/android/settingslib/bluetooth/BluetoothUtils.java"
if [[ -f "$bt_utils_file" ]]; then
python3 - "$bt_utils_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
orig = """    private static boolean isAudioSharingSupported() {
        BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
        try {"""
patched = """    private static boolean isAudioSharingSupported() {
        BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
        if (adapter == null) {
            return false;
        }
        try {"""
if patched in text:
    print("SettingsLib BluetoothUtils null-BluetoothAdapter guard patch is already applied")
elif text.count(orig) == 1:
    path.write_text(text.replace(orig, patched, 1))
    print("applied SettingsLib BluetoothUtils null-BluetoothAdapter guard patch")
else:
    raise SystemExit("could not uniquely locate isAudioSharingSupported in BluetoothUtils.java")
PY
fi

saved_bt_updater="$aosp_root/packages/apps/Settings/src/com/android/settings/bluetooth/SavedBluetoothDeviceUpdater.java"
if [[ -f "$saved_bt_updater" ]]; then
python3 - "$saved_bt_updater" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
orig = """    @Override
    public void forceUpdate() {
        if (mBluetoothAdapter.isEnabled()) {"""
patched = """    @Override
    public void forceUpdate() {
        if (mBluetoothAdapter != null && mLocalManager != null && mBluetoothAdapter.isEnabled()) {"""
if patched in text:
    print("Settings SavedBluetoothDeviceUpdater null-BluetoothAdapter guard patch is already applied")
elif text.count(orig) == 1:
    path.write_text(text.replace(orig, patched, 1))
    print("applied Settings SavedBluetoothDeviceUpdater null-BluetoothAdapter guard patch")
else:
    raise SystemExit("could not uniquely locate forceUpdate in SavedBluetoothDeviceUpdater.java")
PY
fi

bt_dev_updater="$aosp_root/packages/apps/Settings/src/com/android/settings/bluetooth/BluetoothDeviceUpdater.java"
if [[ -f "$bt_dev_updater" ]]; then
python3 - "$bt_dev_updater" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
orig = """        if (BluetoothAdapter.getDefaultAdapter().isEnabled()) {"""
patched = """        final BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
        if (adapter != null && adapter.isEnabled()) {"""
if patched in text:
    print("Settings BluetoothDeviceUpdater null-BluetoothAdapter guard patch is already applied")
elif text.count(orig) == 1:
    path.write_text(text.replace(orig, patched, 1))
    print("applied Settings BluetoothDeviceUpdater null-BluetoothAdapter guard patch")
else:
    raise SystemExit("could not uniquely locate forceUpdate in BluetoothDeviceUpdater.java")
PY
fi

bt_devices_slice="$aosp_root/packages/apps/Settings/src/com/android/settings/homepage/contextualcards/slices/BluetoothDevicesSlice.java"
if [[ -f "$bt_devices_slice" ]]; then
python3 - "$bt_devices_slice" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
orig = """        if (!BluetoothAdapter.getDefaultAdapter().isEnabled()) {"""
patched = """        final BluetoothAdapter btAdapter = BluetoothAdapter.getDefaultAdapter();
        if (btAdapter == null || !btAdapter.isEnabled()) {"""
if patched in text:
    print("Settings BluetoothDevicesSlice null-BluetoothAdapter guard patch is already applied")
elif text.count(orig) == 1:
    path.write_text(text.replace(orig, patched, 1))
    print("applied Settings BluetoothDevicesSlice null-BluetoothAdapter guard patch")
else:
    raise SystemExit("could not uniquely locate getPairedBluetoothDevices in BluetoothDevicesSlice.java")
PY
fi

disc_footer_ctrl="$aosp_root/packages/apps/Settings/src/com/android/settings/connecteddevice/DiscoverableFooterPreferenceController.java"
if [[ -f "$disc_footer_ctrl" ]]; then
python3 - "$disc_footer_ctrl" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
orig_start = """    @Override
    public void onStart() {
        if (mLocalManager == null) {
            return;
        }"""
patched_start = """    @Override
    public void onStart() {
        if (mLocalManager == null || mBluetoothAdapter == null) {
            return;
        }"""
orig_stop = """    @Override
    public void onStop() {
        if (mLocalManager == null) {
            return;
        }"""
patched_stop = """    @Override
    public void onStop() {
        if (mLocalManager == null || mBluetoothAdapter == null) {
            return;
        }"""
updated = text
for label, orig, patched in (("onStart", orig_start, patched_start), ("onStop", orig_stop, patched_stop)):
    if patched not in updated:
        if updated.count(orig) != 1:
            raise SystemExit(f"could not uniquely locate {label} in DiscoverableFooterPreferenceController.java")
        updated = updated.replace(orig, patched, 1)
if updated != text:
    path.write_text(updated)
    print("applied Settings DiscoverableFooterPreferenceController null-BluetoothAdapter guard patch")
else:
    print("Settings DiscoverableFooterPreferenceController null-BluetoothAdapter guard patch is already applied")
PY
fi

for bt_mgr_ctrl in \
    "$aosp_root/packages/apps/Settings/src/com/android/settings/connecteddevice/PreviouslyConnectedDevicePreferenceController.java" \
    "$aosp_root/packages/apps/Settings/src/com/android/settings/connecteddevice/SavedDeviceGroupController.java"; do
if [[ -f "$bt_mgr_ctrl" ]]; then
python3 - "$bt_mgr_ctrl" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
orig = "        mBluetoothAdapter = context.getSystemService(BluetoothManager.class).getAdapter();"
patched = """        final BluetoothManager btMgr = context.getSystemService(BluetoothManager.class);
        mBluetoothAdapter = btMgr != null ? btMgr.getAdapter() : null;"""
if patched in text:
    print(f"Settings {path.name} null-BluetoothManager guard patch is already applied")
elif text.count(orig) == 1:
    path.write_text(text.replace(orig, patched, 1))
    print(f"applied Settings {path.name} null-BluetoothManager guard patch")
else:
    raise SystemExit(f"could not uniquely locate getSystemService(BluetoothManager.class) in {path.name}")
PY
fi
done

# H2/H3: Optional read-only WSA addon disk (PCI 00:03.0 EROFS -> /oem in first_stage_mount,
# then read-only overlayfs onto non-exec /system/{lib64,etc} & /product/{priv-app,app,framework,etc,lib64}
# plus read-only MS_BIND for /system/bin/arm64 in SecondStageMain as u:r:init:s0 BEFORE PropertyInit()).
# Strictly gated on kernel cmdline `androidboot.wsa_addon=1` so stock boots incur zero change/delay.
fsm_android_file="$aosp_root/system/core/init/first_stage_mount_android.cpp"
if [[ -f "$fsm_android_file" ]]; then
python3 - "$fsm_android_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()

marker = "MountWsaOptionalAddonErofs();"
if marker in text:
    print("init first_stage_mount_android WSA addon EROFS patch is already applied")
else:
    inc_anchor = '#include <android-base/strings.h>\n'
    inc_patch = '''#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/strings.h>
#include <dirent.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <thread>
'''
    if text.count(inc_anchor) != 1:
        raise SystemExit("could not uniquely locate strings.h include in first_stage_mount_android.cpp")
    text = text.replace(inc_anchor, inc_patch, 1)

    fn_anchor = "void FirstStageMountAndroid::MountOverlays() {\n"
    fn_patch = '''static void MountWsaOptionalAddonErofs() {
    std::string cmdline;
    if (!android::base::ReadFileToString("/proc/cmdline", &cmdline) ||
        cmdline.find("androidboot.wsa_addon=1") == std::string::npos) {
        return;
    }

    // Locate optional VirtIO block device at PCI 0000:00:03.0 (ro EROFS addon image).
    std::string dev_name;
    unsigned int dev_major = 0;
    unsigned int dev_minor = 0;
    for (int attempt = 0; attempt < 250 && dev_major == 0; ++attempt) {
        const std::string pci_dir = "/sys/bus/pci/devices/0000:00:03.0";
        DIR* dp = opendir(pci_dir.c_str());
        if (dp) {
            struct dirent* ent = nullptr;
            while ((ent = readdir(dp)) != nullptr) {
                if (strncmp(ent->d_name, "virtio", 6) != 0) continue;
                std::string blk_root = pci_dir + "/" + ent->d_name + "/block";
                DIR* bdp = opendir(blk_root.c_str());
                if (!bdp) continue;
                struct dirent* bent = nullptr;
                while ((bent = readdir(bdp)) != nullptr) {
                    if (bent->d_name[0] == '.') continue;
                    std::string dev_file = blk_root + "/" + bent->d_name + "/dev";
                    std::string dev_str;
                    if (android::base::ReadFileToString(dev_file, &dev_str)) {
                        unsigned int maj = 0, min = 0;
                        if (sscanf(dev_str.c_str(), "%u:%u", &maj, &min) == 2 && maj > 0) {
                            dev_name = bent->d_name;
                            dev_major = maj;
                            dev_minor = min;
                            break;
                        }
                    }
                }
                closedir(bdp);
                if (dev_major > 0) break;
            }
            closedir(dp);
        }
        if (dev_major == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }

    if (dev_major == 0) {
        LOG(ERROR) << "WSA_WHP_ADDON_MISSING: androidboot.wsa_addon=1 set but PCI 0000:00:03.0 block device not found";
        return;
    }

    const char* blk_node = "/dev/block/wsa_addon";
    unlink(blk_node);
    if (mknod(blk_node, S_IFBLK | 0600, makedev(dev_major, dev_minor)) != 0) {
        PLOG(ERROR) << "WSA_WHP_ADDON_ERR: mknod " << blk_node << " failed";
        return;
    }

    if (mount(blk_node, "/oem", "erofs", MS_RDONLY | MS_NOATIME, "") != 0) {
        PLOG(ERROR) << "WSA_WHP_ADDON_ERR: mount erofs " << dev_name << " -> /oem failed";
        unlink(blk_node);
        return;
    }
    unlink(blk_node);
    LOG(INFO) << "WSA_WHP_ADDON_EROFS_MOUNTED dev=" << dev_name << " target=/oem";
}

void FirstStageMountAndroid::MountOverlays() {
    MountWsaOptionalAddonErofs();
'''
    if text.count(fn_anchor) != 1:
        raise SystemExit("could not uniquely locate MountOverlays in first_stage_mount_android.cpp")
    text = text.replace(fn_anchor, fn_patch, 1)
    path.write_text(text)
    print("applied init first_stage_mount_android WSA addon EROFS patch")
PY
fi

init_cpp_file="$aosp_root/system/core/init/init.cpp"
if [[ -f "$init_cpp_file" ]]; then
python3 - "$init_cpp_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()

marker = "MountWsaSecondStageAddonOverlays();"
if marker in text:
    print("init.cpp WSA second-stage addon overlayfs patch is already applied")
else:
    anchor = "    PropertyInit();\n"
    patch = '''    // H2/H3: Mount optional read-only addon overlays from /oem as u:r:init:s0 (after SELinux
    // enforcement & kernel->init transition, BEFORE PropertyInit and LoadBootScripts).
    {
        auto MountWsaSecondStageAddonOverlays = []() {
            if (access("/oem/addon.prop", R_OK) != 0) {
                return;
            }
            auto is_dir_path = [](const char* p) -> bool {
                struct stat st{};
                return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
            };
            auto mount_ro_overlay = [&](const char* sub, const char* tag) -> bool {
                std::string upper = std::string("/oem") + sub;
                if (!is_dir_path(upper.c_str()) || !is_dir_path(sub)) {
                    return false;
                }
                std::string opts = "lowerdir=" + upper + ":" + sub;
                if (mount(tag, sub, "overlay", MS_RDONLY | MS_NOATIME, opts.c_str()) != 0) {
                    PLOG(ERROR) << "WSA_WHP_ADDON_ERR: overlay mount " << opts << " -> " << sub << " failed";
                    return false;
                }
                return true;
            };
            int mounted_count = 0;
            static constexpr const char* kOverlayTargets[] = {
                "/system/lib64",
                "/system/etc",
                "/product/priv-app",
                "/product/app",
                "/product/framework",
                "/product/etc",
                "/product/lib64",
                "/system_ext/priv-app",
                "/system_ext/app",
                "/system_ext/framework",
                "/system_ext/etc",
                "/system_ext/lib64",
            };
            for (const char* sub : kOverlayTargets) {
                if (mount_ro_overlay(sub, "overlay-wsa-addon")) {
                    ++mounted_count;
                }
            }
            bool bin_arm64_bound = false;
            if (is_dir_path("/oem/system/bin/arm64") && is_dir_path("/system/bin/arm64")) {
                if (mount("/oem/system/bin/arm64", "/system/bin/arm64", nullptr, MS_BIND | MS_RDONLY, nullptr) == 0) {
                    bin_arm64_bound = true;
                } else {
                    PLOG(ERROR) << "WSA_WHP_ADDON_ERR: bind mount /oem/system/bin/arm64 -> /system/bin/arm64 failed";
                }
            }
            LOG(INFO) << "WSA_WHP_ADDON_OVERLAYS_ACTIVE count=" << mounted_count
                      << " bin_arm64_bound=" << (bin_arm64_bound ? 1 : 0);
        };
        MountWsaSecondStageAddonOverlays();
    }

    PropertyInit();
'''
    if text.count(anchor) != 1:
        raise SystemExit("could not uniquely locate PropertyInit() in init.cpp")
    text = text.replace(anchor, patch, 1)
    path.write_text(text)
    print("applied init.cpp WSA second-stage addon overlayfs patch")
PY
fi

prop_svc_file="$aosp_root/system/core/init/property_service.cpp"
if [[ -f "$prop_svc_file" ]]; then
python3 - "$prop_svc_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()

marker = 'access("/oem/addon.prop", R_OK)'
if marker in text:
    print("init property_service WSA addon.prop patch is already applied")
else:
    anchor = '    load_properties_from_partition("product", /* support_legacy_path_until */ 30);\n'
    patch = '''    load_properties_from_partition("product", /* support_legacy_path_until */ 30);

    if (access("/oem/addon.prop", R_OK) == 0) {
        LOG(INFO) << "Loading WSA optional addon properties from /oem/addon.prop";
        if (auto res = load_properties_from_file("/oem/addon.prop", nullptr, &properties);
            !res.has_value()) {
            LOG(WARNING) << res.error();
        }
    }
'''
    if text.count(anchor) != 1:
        raise SystemExit("could not uniquely locate product build.prop load in property_service.cpp")
    text = text.replace(anchor, patch, 1)
    path.write_text(text)
    print("applied init property_service WSA addon.prop patch")
PY
fi

iam_aidl_file="$aosp_root/frameworks/base/core/java/android/app/IActivityManager.aidl"
if [[ -f "$iam_aidl_file" ]]; then
python3 - "$iam_aidl_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
marker = "wsaManagePackageFreeze("
if marker in text:
    print("IActivityManager.aidl WSA GMS freeze/compact patch is already applied")
else:
    anchor = "    void setPrewarmedApps(in @nullable List<String> added, in @nullable List<String> removed,\n            int userId, boolean triggerOomAdjUpdate);\n}"
    patch = """    void setPrewarmedApps(in @nullable List<String> added, in @nullable List<String> removed,
            int userId, boolean triggerOomAdjUpdate);

    /**
     * WSA H3 optional GMS memory governor hook (requires signature|privileged FORCE_STOP_PACKAGES).
     * action: 0=query, 1=sticky cgroup v2 freeze, 2=synchronous unfreeze, 3=MADV_PAGEOUT compact.
     * Returns [procCount, frozenCount, totalRssKb, totalSwapKb, primaryPid, freezerSupported].
     * @hide
     */
    long[] wsaManagePackageFreeze(String packageName, int userId, int action);
}"""
    if text.count(anchor) != 1:
        raise SystemExit("could not uniquely locate setPrewarmedApps end in IActivityManager.aidl")
    path.write_text(text.replace(anchor, patch, 1))
    print("applied IActivityManager.aidl WSA GMS freeze/compact patch")
PY
fi

cao_java_file="$aosp_root/frameworks/base/services/core/java/com/android/server/am/CachedAppOptimizer.java"
if [[ -f "$cao_java_file" ]]; then
python3 - "$cao_java_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
marker = "void wsaFreezeProcessSync("
if marker in text:
    print("CachedAppOptimizer.java WSA GMS sync freeze/compact patch is already applied")
else:
    anchor = """    boolean isProcessFrozen(int pid) {
        synchronized (mProcLock) {
            return mFrozenProcesses.contains(pid);
        }
    }"""
    patch = anchor + """

    @SuppressWarnings("GuardedBy")
    void wsaFreezeProcessSync(ProcessRecord proc) {
        final int pid;
        final int cgroupUid;
        synchronized (mAm) {
            synchronized (mProcLock) {
                synchronized (mFreezerLock) {
                    pid = proc.getPid();
                    if (pid <= 0) {
                        return;
                    }
                    cgroupUid = proc.getCgroupUid();
                    final ProcessCachedOptimizerRecord opt = proc.mOptRecord;
                    opt.setFreezeSticky(true);
                    if (opt.isPendingFreeze() && mFreezeHandler != null) {
                        mFreezeHandler.removeMessages(SET_FROZEN_PROCESS_MSG, proc);
                        opt.setPendingFreeze(false);
                    }
                    if (opt.isFrozen() && Process.isProcessFrozen(pid, cgroupUid)) {
                        return;
                    }
                }
            }
        }
        // Drain pending binder transactions outside AMS locks so system_server cannot deadlock.
        for (int attempt = 0; attempt < 4; attempt++) {
            try {
                if (mFreezer.freezeBinder(pid, true, 150) == 0) {
                    break;
                }
            } catch (RuntimeException ignored) {
                break;
            }
            SystemClock.sleep(50);
        }
        synchronized (mAm) {
            synchronized (mProcLock) {
                synchronized (mFreezerLock) {
                    if (proc.getPid() != pid || pid <= 0) {
                        return;
                    }
                    final ProcessCachedOptimizerRecord opt = proc.mOptRecord;
                    try {
                        mFreezer.setProcessFrozen(pid, cgroupUid, true);
                        opt.setFreezeSticky(true);
                        opt.setFreezeUnfreezeTime(SystemClock.uptimeMillis());
                        opt.setUnfreezeReason(UNFREEZE_REASON_NONE);
                        opt.setFrozen(true);
                        opt.setHasCollectedFrozenPSS(false);
                        mFrozenProcesses.put(pid, proc);
                        mAm.mProcessStateController.setFrozenProcessCount(mFrozenProcesses.size());
                    } catch (RuntimeException e) {
                        Slog.w(TAG_AM, "wsaFreezeProcessSync failed for pid=" + pid + ": " + e);
                    }
                }
            }
        }
    }

    @SuppressWarnings("GuardedBy")
    void wsaUnfreezeProcessSync(ProcessRecord proc) {
        synchronized (mAm) {
            synchronized (mProcLock) {
                synchronized (mFreezerLock) {
                    final ProcessCachedOptimizerRecord opt = proc.mOptRecord;
                    opt.setFreezeSticky(false);
                    if (opt.isPendingFreeze() && mFreezeHandler != null) {
                        mFreezeHandler.removeMessages(SET_FROZEN_PROCESS_MSG, proc);
                        opt.setPendingFreeze(false);
                    }
                    final int pid = proc.getPid();
                    if (pid <= 0) {
                        return;
                    }
                    try {
                        mFreezer.freezeBinder(pid, false, FREEZE_BINDER_TIMEOUT_MS);
                    } catch (RuntimeException ignored) {
                    }
                    try {
                        mFreezer.setProcessFrozen(pid, proc.getCgroupUid(), false);
                    } catch (RuntimeException e) {
                        Slog.w(TAG_AM, "wsaUnfreezeProcessSync failed for pid=" + pid + ": " + e);
                    }
                    opt.setFreezeUnfreezeTime(SystemClock.uptimeMillis());
                    opt.setUnfreezeReason(UNFREEZE_REASON_NONE);
                    opt.setFrozen(false);
                    mFrozenProcesses.delete(pid);
                    mAm.mProcessStateController.setFrozenProcessCount(mFrozenProcesses.size());
                    final UidRecord uidRec = proc.getUidRecord();
                    if (uidRec != null && uidRec.isFrozen()) {
                        uidRec.setFrozen(false);
                        postUidFrozenMessage(uidRec.getUid(), false);
                    }
                }
            }
        }
    }

    void wsaCompactProcessSync(ProcessRecord proc) {
        final int pid = proc.getPid();
        if (pid <= 0) {
            return;
        }
        try {
            mProcessDependencies.performCompaction(COMPACT_PROFILE_FULL, pid);
        } catch (IOException | RuntimeException e) {
            Slog.w(TAG_AM, "wsaCompactProcessSync failed for pid=" + pid + ": " + e);
        }
    }"""
    if text.count(anchor) != 1:
        raise SystemExit("could not uniquely locate isProcessFrozen in CachedAppOptimizer.java")
    path.write_text(text.replace(anchor, patch, 1))
    print("applied CachedAppOptimizer.java WSA GMS sync freeze/compact patch")
PY
fi

ams_java_file="$aosp_root/frameworks/base/services/core/java/com/android/server/am/ActivityManagerService.java"
if [[ -f "$ams_java_file" ]]; then
python3 - "$ams_java_file" <<'PY'
from pathlib import Path
import sys

path = Path(sys.argv[1])
text = path.read_text()
marker = "mCachedAppOptimizer.wsaFreezeProcessSync("
if marker in text:
    print("ActivityManagerService.java WSA GMS freeze/compact patch is already applied")
else:
    anchor = """    @Override
    public boolean isProcessFrozen(int pid) {
        enforceCallingPermission(permission.DUMP, "isProcessFrozen()");
        return mCachedAppOptimizer.isProcessFrozen(pid);
    }"""
    patch = anchor + """

    @Override
    public long[] wsaManagePackageFreeze(String packageName, int userId, int action) {
        enforceCallingPermission(android.Manifest.permission.FORCE_STOP_PACKAGES,
                "wsaManagePackageFreeze()");
        final boolean freezerSupported = mCachedAppOptimizer.useFreezer();
        if (packageName == null || packageName.isEmpty()) {
            return new long[] {0L, 0L, 0L, 0L, 0L, freezerSupported ? 1L : 0L};
        }
        final long callingId = Binder.clearCallingIdentity();
        try {
            final ArrayList<ProcessRecord> targets = new ArrayList<>();
            synchronized (this) {
                synchronized (mProcLock) {
                    final ArrayList<ProcessRecord> lru = mProcessList.getLruProcessesLOSP();
                    for (int i = lru.size() - 1; i >= 0; i--) {
                        final ProcessRecord proc = lru.get(i);
                        if (proc == null || proc.userId != userId || proc.getPid() <= 0) {
                            continue;
                        }
                        final boolean match =
                                packageName.equals(proc.info != null ? proc.info.packageName : null)
                                        || (proc.getPkgList() != null
                                                && proc.getPkgList().containsKey(packageName));
                        if (!match) {
                            continue;
                        }
                        targets.add(proc);
                    }
                }
            }
            for (int i = 0; i < targets.size(); i++) {
                final ProcessRecord proc = targets.get(i);
                if (action == 1) {
                    mCachedAppOptimizer.wsaFreezeProcessSync(proc);
                } else if (action == 2) {
                    mCachedAppOptimizer.wsaUnfreezeProcessSync(proc);
                } else if (action == 3) {
                    mCachedAppOptimizer.wsaCompactProcessSync(proc);
                }
            }
            long procCount = 0L;
            long frozenCount = 0L;
            long totalRssKb = 0L;
            long totalSwapKb = 0L;
            long primaryPid = 0L;
            for (int i = 0; i < targets.size(); i++) {
                final ProcessRecord proc = targets.get(i);
                final int pid = proc.getPid();
                if (pid <= 0) {
                    continue;
                }
                procCount++;
                if (primaryPid == 0L || packageName.equals(proc.processName)) {
                    primaryPid = pid;
                }
                try {
                    if (android.os.Process.isProcessFrozen(pid, proc.getCgroupUid())) {
                        frozenCount++;
                    }
                } catch (RuntimeException ignored) {
                }
                try (java.io.BufferedReader br = new java.io.BufferedReader(
                        new java.io.FileReader("/proc/" + pid + "/status"))) {
                    String ln;
                    while ((ln = br.readLine()) != null) {
                        if (ln.startsWith("VmRSS:")) {
                            totalRssKb += wsaParseProcStatusKb(ln);
                        } else if (ln.startsWith("VmSwap:")) {
                            totalSwapKb += wsaParseProcStatusKb(ln);
                        }
                    }
                } catch (java.io.IOException ignored) {
                }
            }
            return new long[] {
                procCount,
                frozenCount,
                totalRssKb,
                totalSwapKb,
                primaryPid,
                freezerSupported ? 1L : 0L
            };
        } finally {
            Binder.restoreCallingIdentity(callingId);
        }
    }

    private static long wsaParseProcStatusKb(String line) {
        final int colon = line.indexOf(':');
        if (colon < 0) return 0L;
        final String[] parts = line.substring(colon + 1).trim().split("\\\\s+");
        if (parts.length == 0) return 0L;
        try {
            return Long.parseLong(parts[0]);
        } catch (NumberFormatException e) {
            return 0L;
        }
    }"""
    if text.count(anchor) != 1:
        raise SystemExit("could not uniquely locate isProcessFrozen in ActivityManagerService.java")
    path.write_text(text.replace(anchor, patch, 1))
    print("applied ActivityManagerService.java WSA GMS freeze/compact patch")
PY
fi
