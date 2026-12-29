#!/usr/bin/env python3
from pathlib import Path
import sys


root = Path(sys.argv[1])
patch_index = 0


def replace(relative: str, original: str, patched: str) -> None:
    global patch_index
    patch_index += 1
    path = root / relative
    text = path.read_text()
    if patched in text:
        print(f"Hyper-V release patch already applied: {relative}")
        return
    if text.count(original) != 1:
        raise SystemExit(
            f"could not uniquely locate Hyper-V release patch "
            f"#{patch_index} in {relative}"
        )
    path.write_text(text.replace(original, patched, 1))
    print(f"applied Hyper-V release patch: {relative}")


replace(
    "device/google/cuttlefish/vsoc_x86_64_only/phone/aosp_cf.mk",
    "$(call inherit-product, $(SRC_TARGET_DIR)/product/telephony_system_ext.mk)\n",
    """ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
$(call inherit-product, $(SRC_TARGET_DIR)/product/telephony_system_ext.mk)
endif
""",
)
replace(
    "device/google/cuttlefish/vsoc_x86_64_only/phone/aosp_cf.mk",
    """# Nested virtualization support
$(call inherit-product, packages/modules/Virtualization/apex/product_packages.mk)

# AiSeal feature
$(call inherit-product, device/google/cuttlefish/shared/aiseal/device_vendor.mk)
""",
    """ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
# Nested virtualization support
$(call inherit-product, packages/modules/Virtualization/apex/product_packages.mk)

# AiSeal feature
$(call inherit-product, device/google/cuttlefish/shared/aiseal/device_vendor.mk)
endif
""",
)
replace(
    "build/make/target/product/generic_system.mk",
    "$(call inherit-product, $(SRC_TARGET_DIR)/product/telephony_system.mk)\n",
    """ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
$(call inherit-product, $(SRC_TARGET_DIR)/product/telephony_system.mk)
endif
""",
)
replace(
    "build/make/target/product/generic_system.mk",
    """# Shared java libs
PRODUCT_PACKAGES += \\
    com.android.nfc_extras \\

# Applications
PRODUCT_PACKAGES += \\
    LiveWallpapersPicker \\
    PartnerBookmarksProvider \\
    preinstalled-packages-platform-generic-system.xml \\
    Stk \\
    Tag \\
""",
    """# Shared java libs
ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_PACKAGES += \\
    com.android.nfc_extras
endif

# Applications
PRODUCT_PACKAGES += \\
    LiveWallpapersPicker \\
    PartnerBookmarksProvider \\
    preinstalled-packages-platform-generic-system.xml

ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_PACKAGES += \\
    Stk \\
    Tag
endif
""",
)
replace(
    "build/make/target/product/aosp_product.mk",
    "$(call inherit-product, $(SRC_TARGET_DIR)/product/telephony_product.mk)\n",
    """ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
$(call inherit-product, $(SRC_TARGET_DIR)/product/telephony_product.mk)
endif
""",
)
replace(
    "build/make/target/product/aosp_product.mk",
    """# Telephony:
#   Provide a APN configuration to GSI product
PRODUCT_COPY_FILES += \\
    device/sample/etc/apns-full-conf.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/apns-conf.xml
""",
    """# Telephony:
#   Provide a APN configuration to GSI product
ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_COPY_FILES += \\
    device/sample/etc/apns-full-conf.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/apns-conf.xml
endif
""",
)
replace(
    "build/make/target/product/handheld_product.mk",
    "    SettingsIntelligence \\\n    frameworks-base-overlays\n\nPRODUCT_PACKAGES_DEBUG += \\\n",
    """    SettingsIntelligence \\
    frameworks-base-overlays

ifneq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_PACKAGES := $(filter-out Camera2,$(PRODUCT_PACKAGES))
endif

PRODUCT_PACKAGES_DEBUG += \\
""",
)
replace(
    "build/make/target/product/media_system.mk",
    """ifeq ($(RELEASE_PACKAGE_COMPUTER_CONTROL),true)
  PRODUCT_PACKAGES += VirtualDeviceManager
endif
""",
    """ifeq ($(RELEASE_PACKAGE_COMPUTER_CONTROL),true)
  ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
  PRODUCT_PACKAGES += VirtualDeviceManager
  endif
endif

ifneq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_PACKAGES := $(filter-out CompanionDeviceManager,$(PRODUCT_PACKAGES))
endif
""",
)
replace(
    "build/make/target/product/handheld_system.mk",
    """PRODUCT_PACKAGES += framework-audio_effects.xml

# LINT.ThenChange(/target/product/generic/Android.bp)
""",
    """PRODUCT_PACKAGES += framework-audio_effects.xml

ifneq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_PACKAGES := $(filter-out \\
    BluetoothMidiService \\
    CameraExtensionsProxy \\
    DeviceAsWebcam \\
    DeviceDiagnostics \\
    MmsService \\
    SecureElement \\
    SimAppDialog \\
    TeleService \\
    TelephonyProvider \\
    TelephonyProviderHsum \\
    Traceur \\
    virtual_camera, \\
    $(PRODUCT_PACKAGES))
endif

# LINT.ThenChange(/target/product/generic/Android.bp)
""",
)
replace(
    "build/make/target/product/handheld_system.mk",
    """    TelephonyProviderHsum \\
    Traceur, \\
    $(PRODUCT_PACKAGES))
""",
    """    TelephonyProviderHsum \\
    Traceur \\
    virtual_camera, \\
    $(PRODUCT_PACKAGES))
""",
)
replace(
    "build/make/target/product/base_product.mk",
    """    preinstalled-packages-base-product.xml \\

# Packages included only for eng or userdebug builds, previously debug tagged
""",
    """    preinstalled-packages-base-product.xml \\

ifneq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_PACKAGES := $(filter-out \
    com.android.hardware.biometrics.fingerprint.virtual, \
    $(PRODUCT_PACKAGES))
endif

# Packages included only for eng or userdebug builds, previously debug tagged
""",
)
replace(
    "build/make/target/product/base_system.mk",
    """    voip-common \\
    vold \\
    watchdogd \\
    wifi.rc \\
    wm \\

ifeq ($(RELEASE_CROSS_DEVICE_SYNC),true)
""",
    """    voip-common \\
    vold \\
    watchdogd \\
    wifi.rc \\
    wm \\

ifneq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
ifeq ($(TARGET_BUILD_VARIANT),user)
PRODUCT_PACKAGES := $(filter-out \\
    CtsShimPrebuilt \\
    CtsShimPrivPrebuilt \\
    adbd_system_api \\
    com.android.adbd, \\
    $(PRODUCT_PACKAGES))
endif
endif

ifeq ($(RELEASE_CROSS_DEVICE_SYNC),true)
""",
)
replace(
    "build/make/target/product/base_system.mk",
    """ifneq (,$(filter true,$(NATIVE_OMAPI)))
    PRODUCT_PACKAGES += \\
        omapi
else
    PRODUCT_PACKAGES += \\
        SecureElement
endif
""",
    """ifneq (,$(filter true,$(NATIVE_OMAPI)))
    PRODUCT_PACKAGES += \\
        omapi
else
    ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
    PRODUCT_PACKAGES += \\
        SecureElement
    endif
endif
""",
)
replace(
    "build/make/target/product/base_system.mk",
    """ifneq (,$(RELEASE_AISEAL_FRAMEWORK))
    PRODUCT_PACKAGES += \\
        aisealhostservice \\
        AppSearchAiSealConfig
endif
""",
    """ifneq (,$(RELEASE_AISEAL_FRAMEWORK))
ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
    PRODUCT_PACKAGES += \\
        aisealhostservice \\
        AppSearchAiSealConfig
endif
endif
""",
)
replace(
    "build/make/target/product/base_vendor.mk",
    "    watchdogd.recovery \\\n",
    """    watchdogd.recovery \\

ifneq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
ifeq ($(TARGET_BUILD_VARIANT),user)
PRODUCT_PACKAGES := $(filter-out adbd.recovery,$(PRODUCT_PACKAGES))
endif
endif
""",
)
replace(
    "device/google/cuttlefish/shared/phone/device_vendor.mk",
    """$(call inherit-product, device/google/cuttlefish/shared/biometrics_face/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/biometrics_fingerprint/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/bluetooth/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/consumerir/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/gnss/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/graphics/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/identity/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/reboot_escrow/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/vibrator/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/secure_element/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/swiftshader/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/telephony/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/sensors/device_vendor.mk)
""",
    """ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
$(call inherit-product, device/google/cuttlefish/shared/biometrics_face/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/biometrics_fingerprint/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/bluetooth/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/consumerir/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/gnss/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/identity/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/reboot_escrow/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/vibrator/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/secure_element/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/telephony/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/sensors/device_vendor.mk)
endif
$(call inherit-product, device/google/cuttlefish/shared/graphics/device_vendor.mk)
ifneq ($(TARGET_PRODUCT),aosp_whp_x86_64)
$(call inherit-product, device/google/cuttlefish/shared/swiftshader/device_vendor.mk)
endif
""",
)
replace(
    "device/google/cuttlefish/shared/phone/device_vendor.mk",
    """# Loads the camera HAL and which set of cameras is required.
$(call inherit-product, device/google/cuttlefish/shared/camera/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/camera/config/standard.mk)
""",
    """# Loads the camera HAL and which set of cameras is required.
ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
$(call inherit-product, device/google/cuttlefish/shared/camera/device_vendor.mk)
$(call inherit-product, device/google/cuttlefish/shared/camera/config/standard.mk)
endif
""",
)
replace(
    "device/google/cuttlefish/shared/phone/device_vendor.mk",
    """# MotionContext HAL
PRODUCT_PACKAGES += \\
    android.hardware.motioncontext-service.default

# NFC AIDL HAL
PRODUCT_PACKAGES += \\
    com.android.hardware.nfc
""",
    """ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
# MotionContext HAL
PRODUCT_PACKAGES += \\
    android.hardware.motioncontext-service.default

# NFC AIDL HAL
PRODUCT_PACKAGES += \\
    com.android.hardware.nfc
endif
""",
)
replace(
    "device/google/cuttlefish/shared/phone/device_vendor.mk",
    """# Enable pvmfw partition for Cuttlefish phone targets
PRODUCT_BUILD_PVMFW_IMAGE := true
""",
    """# Enable pvmfw partition for Cuttlefish phone targets
ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_BUILD_PVMFW_IMAGE := true
endif
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """PRODUCT_PRODUCT_PROPERTIES += \\
    persist.adb.tcp.port=5555 \\
    ro.com.google.locationfeatures=1 \\
    persist.sys.fuse.passthrough.enable=true
""",
    """PRODUCT_PRODUCT_PROPERTIES += \\
    persist.sys.fuse.passthrough.enable=true

ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_PRODUCT_PROPERTIES += \\
    persist.adb.tcp.port=5555 \\
    ro.com.google.locationfeatures=1
endif
""",
)
adbconnection_file = root / "packages/modules/adb/libs/adbconnection/Android.bp"
adbconnection_text = adbconnection_file.read_text()
adbconnection_patched = '    apex_available: ["com.android.adbd"],\n'
if adbconnection_patched not in adbconnection_text:
    adbconnection_legacy = '''    apex_available: [
        "com.android.adbd",
        "com.android.art",
        "com.android.art.debug",
    ],
'''
    adbconnection_select_legacy = '''    apex_available: select(soong_config_variable("cuttlefish_config", "wsa_release"), {
        true: [
            "com.android.art",
        ],
        default: [
            "com.android.adbd",
        ],
    }),
'''
    if adbconnection_select_legacy in adbconnection_text:
        adbconnection_text = adbconnection_text.replace(
            adbconnection_select_legacy,
            adbconnection_patched,
            1,
        )
    elif adbconnection_legacy in adbconnection_text:
        adbconnection_text = adbconnection_text.replace(
            adbconnection_legacy,
            adbconnection_patched,
            1,
        )
    elif adbconnection_text.count('    apex_available: ["com.android.adbd"],\n') == 1:
        adbconnection_text = adbconnection_text.replace(
            '    apex_available: ["com.android.adbd"],\n',
            adbconnection_patched,
            1,
        )
    else:
        raise SystemExit(
            "could not locate libadbconnection_client apex availability"
        )
    adbconnection_file.write_text(adbconnection_text)
    print("applied Hyper-V ADB client apex availability")
else:
    print("Hyper-V ADB client apex availability already applied")

adbconnection_wsa = '''cc_library {
    name: "libadbconnection_client_wsa",
    stem: "libadbconnection_client",
    srcs: [
        "adbconnection_client.cpp",
        "common.cpp",
    ],
    export_include_dirs: ["include"],
    stl: "libc++_static",
    shared_libs: ["liblog"],
    static_libs: [
        "libbase",
        "libapp_processes_protos_lite",
        "libprotobuf-cpp-lite",
    ],
    defaults: ["adbd_defaults"],
    visibility: ["//art:__subpackages__"],
    min_sdk_version: "30",
    apex_available: [
        "com.android.art",
        "com.android.art.debug",
    ],
    use_version_lib: false,
    compile_multilib: "both",
    target: {
        linux: {
            version_script: "libadbconnection_client.map.txt",
        },
        darwin: {
            enabled: false,
        },
    },
}

'''
if 'name: "libadbconnection_client_wsa"' not in adbconnection_text:
    marker = "cc_test_host {\n    name: \"libadbconnection_test\","
    if adbconnection_text.count(marker) != 1:
        raise SystemExit("could not locate libadbconnection_test insertion point")
    adbconnection_text = adbconnection_text.replace(
        marker,
        adbconnection_wsa + marker,
        1,
    )
    adbconnection_file.write_text(adbconnection_text)
    print("added WSA-local ART ADB client module")
else:
    print("WSA-local ART ADB client module already present")
    module_start = adbconnection_text.index(
        'name: "libadbconnection_client_wsa"'
    )
    module_end = adbconnection_text.index(
        "\n}\n\ncc_test_host",
        module_start,
    )
    module_block = adbconnection_text[module_start:module_end]
    if "host_supported: true" in module_block:
        updated_block = module_block.replace(
            "    host_supported: true,\n",
            "",
            1,
        )
        adbconnection_text = (
            adbconnection_text[:module_start]
            + updated_block
            + adbconnection_text[module_end:]
        )
        adbconnection_file.write_text(adbconnection_text)
        print("removed host duplicate from WSA-local ART ADB client")
        module_block = updated_block
    if 'apex_available: ["com.android.art"],' in module_block:
        updated_block = module_block.replace(
            '    apex_available: ["com.android.art"],\n',
            '''    apex_available: [
        "com.android.art",
        "com.android.art.debug",
    ],
''',
            1,
        )
        module_start = adbconnection_text.index(
            'name: "libadbconnection_client_wsa"'
        )
        module_end = adbconnection_text.index(
            "\n}\n\ncc_test_host",
            module_start,
        )
        adbconnection_text = (
            adbconnection_text[:module_start]
            + updated_block
            + adbconnection_text[module_end:]
        )
        adbconnection_file.write_text(adbconnection_text)
        print("added ART debug availability to WSA-local ADB client")
art_apex_file = root / "art/build/apex/Android.bp"
art_apex_text = art_apex_file.read_text()
art_apex_patched = '''        "libexpat",
        "libopenjdkjvm",
    ] + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
        true: [
            "libadbconnection_client_wsa",
        ],
        default: [],
    }),
'''
if art_apex_patched not in art_apex_text:
    art_apex_legacy = '''        "libexpat",
        "libopenjdkjvm",
    ] + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
        true: [
            "libadbconnection_client",
        ],
        default: [],
    }),
'''
    art_apex_bad_default = art_apex_patched.replace(
        "        default: [],\n",
        '''        default: [
            "libadbconnection_client",
        ],
''',
        1,
    )
    if art_apex_legacy in art_apex_text:
        art_apex_text = art_apex_text.replace(
            art_apex_legacy,
            art_apex_patched,
            1,
        )
    elif art_apex_bad_default in art_apex_text:
        art_apex_text = art_apex_text.replace(
            art_apex_bad_default,
            art_apex_patched,
            1,
        )
    else:
        art_apex_original = '''        "libexpat",
        "libopenjdkjvm",
    ],
'''
        if art_apex_text.count(art_apex_original) != 1:
            raise SystemExit("could not locate ART APEX client insertion point")
        art_apex_text = art_apex_text.replace(
            art_apex_original,
            art_apex_patched,
            1,
        )
    art_apex_file.write_text(art_apex_text)
    print("added WSA-local client to ART APEX")
else:
    print("WSA-local client already present in ART APEX")
art_adbconnection_file = root / "art/adbconnection/Android.bp"
art_adbconnection_text = art_adbconnection_file.read_text()
art_adbconnection_patched = '''    shared_libs: [
        "libbase",
    ],

    target: {
        android: {
            shared_libs: select(soong_config_variable("cuttlefish_config", "wsa_release"), {
                true: [
                    "libadbconnection_client_wsa",
                ],
                default: [
                    "libadbconnection_client",
                ],
            }),
        },
        host: {
            shared_libs: [
                "libadbconnection_client",
            ],
        },
    },
'''
if art_adbconnection_patched not in art_adbconnection_text:
    art_adbconnection_legacy = '''    shared_libs: [
        "libbase",
    ] + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
        true: [
            "libadbconnection_client_wsa",
        ],
        default: [
            "libadbconnection_client",
        ],
    }),
'''
    art_adbconnection_intermediate = '''    shared_libs: [
        "libbase",
        "libadbconnection_client",
    ],

    target: {
        android: {
            shared_libs: select(soong_config_variable("cuttlefish_config", "wsa_release"), {
                true: [
                    "libadbconnection_client_wsa",
                ],
                default: [],
            }),
            exclude_shared_libs: select(soong_config_variable("cuttlefish_config", "wsa_release"), {
                true: [
                    "libadbconnection_client",
                ],
                default: [],
            }),
        },
    },
'''
    art_adbconnection_original = '''    shared_libs: [
        "libbase",
        "libadbconnection_client",
    ],
'''
    art_adbconnection_no_default = art_adbconnection_patched.replace(
        '''                default: [
                    "libadbconnection_client",
                ],
''',
        "                default: [],\n",
        1,
    )
    if art_adbconnection_no_default in art_adbconnection_text:
        art_adbconnection_text = art_adbconnection_text.replace(
            art_adbconnection_no_default,
            art_adbconnection_patched,
            1,
        )
    elif art_adbconnection_intermediate in art_adbconnection_text:
        art_adbconnection_text = art_adbconnection_text.replace(
            art_adbconnection_intermediate,
            art_adbconnection_patched,
            1,
        )
    elif art_adbconnection_legacy in art_adbconnection_text:
        art_adbconnection_text = art_adbconnection_text.replace(
            art_adbconnection_legacy,
            art_adbconnection_patched,
            1,
        )
    elif art_adbconnection_text.count(art_adbconnection_original) == 1:
        art_adbconnection_text = art_adbconnection_text.replace(
            art_adbconnection_original,
            art_adbconnection_patched,
            1,
        )
    else:
        raise SystemExit("could not locate ART adbconnection library linkage")
    art_adbconnection_file.write_text(art_adbconnection_text)
    print("made ART adbconnection client linkage target-specific")
else:
    print("ART adbconnection client linkage already target-specific")
pairing_auth_file = root / "packages/modules/adb/pairing_auth/Android.bp"
pairing_auth_text = pairing_auth_file.read_text()
pairing_auth_wsa = '''cc_library {
    name: "libadb_pairing_auth_wsa",
    stem: "libadb_pairing_auth",
    defaults: ["libadb_pairing_auth_defaults"],
    min_sdk_version: "30",
    apex_available: ["//apex_available:platform"],
    host_supported: false,
}

'''
if 'name: "libadb_pairing_auth_wsa"' not in pairing_auth_text:
    marker = """// For running atest (b/147158681)
cc_library_static {
    name: "libadb_pairing_auth_static",
"""
    if pairing_auth_text.count(marker) != 1:
        raise SystemExit("could not locate WSA pairing auth insertion point")
    pairing_auth_text = pairing_auth_text.replace(
        marker,
        pairing_auth_wsa + marker,
        1,
    )
    pairing_auth_file.write_text(pairing_auth_text)
    print("added WSA-local ADB pairing auth library")
elif pairing_auth_wsa not in pairing_auth_text:
    raise SystemExit("WSA pairing auth library has an unexpected definition")
else:
    print("WSA-local ADB pairing auth library already present")

pairing_connection_file = (
    root / "packages/modules/adb/pairing_connection/Android.bp"
)
pairing_connection_text = pairing_connection_file.read_text()
pairing_connection_wsa = '''cc_library {
    name: "libadb_pairing_connection_wsa",
    stem: "libadb_pairing_connection",
    defaults: ["libadb_pairing_connection_defaults"],
    min_sdk_version: "30",
    apex_available: ["//apex_available:platform"],
    host_supported: false,
    exclude_shared_libs: ["libadb_pairing_auth"],
    shared_libs: ["libadb_pairing_auth_wsa"],
    static_libs: [
        "libadb_protos",
        "libadb_tls_connection",
        "libprotobuf-cpp-lite",
    ],
}

'''
if 'name: "libadb_pairing_connection_wsa"' not in pairing_connection_text:
    marker = """// For running atest (b/147158681)
cc_library_static {
    name: "libadb_pairing_connection_static",
"""
    if pairing_connection_text.count(marker) != 1:
        raise SystemExit("could not locate WSA pairing connection insertion point")
    pairing_connection_text = pairing_connection_text.replace(
        marker,
        pairing_connection_wsa + marker,
        1,
    )
    print("added WSA-local ADB pairing connection library")
else:
    if pairing_connection_wsa not in pairing_connection_text:
        raise SystemExit(
            "WSA pairing connection library has an unexpected definition"
        )
    print("WSA-local ADB pairing connection library already present")

pairing_server_wsa = '''cc_library {
    name: "libadb_pairing_server_wsa",
    stem: "libadb_pairing_server",
    defaults: ["libadb_pairing_server_defaults"],
    min_sdk_version: "30",
    apex_available: ["//apex_available:platform"],
    host_supported: false,
    exclude_shared_libs: [
        "libadb_pairing_auth",
        "libadb_pairing_connection",
    ],
    shared_libs: [
        "libadb_pairing_auth_wsa",
        "libadb_pairing_connection_wsa",
    ],
    static_libs: [
        "libadb_crypto",
        "libadb_protos",
    ],
}

'''
if 'name: "libadb_pairing_server_wsa"' not in pairing_connection_text:
    marker = """// For adb-jni tests to mock pairing_server.
cc_library_headers {
    name: "libadb_pairing_server_headers",
"""
    if pairing_connection_text.count(marker) != 1:
        raise SystemExit("could not locate WSA pairing server insertion point")
    pairing_connection_text = pairing_connection_text.replace(
        marker,
        pairing_server_wsa + marker,
        1,
    )
    print("added WSA-local ADB pairing server library")
else:
    if pairing_server_wsa not in pairing_connection_text:
        raise SystemExit("WSA pairing server library has an unexpected definition")
    print("WSA-local ADB pairing server library already present")
pairing_connection_file.write_text(pairing_connection_text)

replace(
    "frameworks/base/services/core/jni/Android.bp",
    '''    shared_libs: [
        "libadb_pairing_server",
        "libadb_pairing_connection",
        "libandroid",
''',
    '''    shared_libs: select(soong_config_variable("cuttlefish_config", "wsa_release"), {
        true: [
            "libadb_pairing_server_wsa",
            "libadb_pairing_connection_wsa",
        ],
        default: [
            "libadb_pairing_server",
            "libadb_pairing_connection",
        ],
    }) + [
        "libandroid",
''',
)
replace(
    "frameworks/base/services/core/jni/adb/Android.bp",
    '''    shared_libs: [
        "adb_jni_pairing_server_flags_cc_lib",
        "libadb_pairing_server",
        "libadb_pairing_connection",
        "libbase",
        "libutils",
        "liblog",
        "server_configurable_flags",
    ],
''',
    '''    shared_libs: [
        "adb_jni_pairing_server_flags_cc_lib",
        "libbase",
        "libutils",
        "liblog",
        "server_configurable_flags",
    ] + select(soong_config_variable("cuttlefish_config", "wsa_release"), {
        true: [
            "libadb_pairing_server_wsa",
            "libadb_pairing_connection_wsa",
        ],
        default: [
            "libadb_pairing_server",
            "libadb_pairing_connection",
        ],
    }),
''',
)
replace(
    "frameworks/base/services/proguard.flags",
    '''-keep,allowoptimization,allowaccessmodification class com.android.server.location.gnss.hal.GnssNative { *; }
''',
    '''-keep,allowoptimization,allowaccessmodification class com.android.server.location.gnss.GnssNetworkConnectivityHandler { *; }
-keep,allowoptimization,allowaccessmodification class com.android.server.location.gnss.GnssVisibilityControl { *; }
-keep,allowoptimization,allowaccessmodification class com.android.server.location.gnss.hal.GnssNative { *; }
''',
)
adb_proto_file = root / "packages/modules/adb/proto/Android.bp"
adb_proto_text = adb_proto_file.read_text()
adb_proto_patched = '''    apex_available: [
        "//apex_available:platform",
        "com.android.art",
        "com.android.art.debug",
    ],
'''
if adb_proto_patched not in adb_proto_text:
    adb_proto_legacy = '''    apex_available: [
        "//apex_available:platform",
        "com.android.art",
    ],
'''
    if adb_proto_legacy in adb_proto_text:
        adb_proto_text = adb_proto_text.replace(
            adb_proto_legacy,
            adb_proto_patched,
            1,
        )
    elif adb_proto_text.count(
        '    apex_available: ["//apex_available:platform"],\n'
    ) == 1:
        adb_proto_text = adb_proto_text.replace(
            '    apex_available: ["//apex_available:platform"],\n',
            adb_proto_patched,
            1,
        )
    else:
        raise SystemExit("could not locate process protobuf APEX availability")
    adb_proto_file.write_text(adb_proto_text)
    print("added ART availability to process protobuf dependency")
else:
    print("ART availability already present for process protobuf dependency")
replace(
    "device/google/cuttlefish/shared/device.mk",
    """# Weaver aidl HAL
#
PRODUCT_PACKAGES += \\
    com.android.hardware.weaver.cf

PRODUCT_VENDOR_PROPERTIES += \\
    ro.boot.vendor.apex.com.android.hardware.weaver=none
""",
    """# Hyper-V has no Weaver implementation.
PRODUCT_VENDOR_PROPERTIES += \\
    ro.boot.vendor.apex.com.android.hardware.weaver=none
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """# Contexthub HAL
#
LOCAL_CONTEXTHUB_PRODUCT_PACKAGE ?= \\
    com.android.hardware.contexthub
PRODUCT_PACKAGES += $(LOCAL_CONTEXTHUB_PRODUCT_PACKAGE)
""",
    """ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
# Contexthub HAL
LOCAL_CONTEXTHUB_PRODUCT_PACKAGE ?= \\
    com.android.hardware.contexthub
PRODUCT_PACKAGES += $(LOCAL_CONTEXTHUB_PRODUCT_PACKAGE)
endif
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """# Gatekeeper
#
PRODUCT_PACKAGES += \\
  com.android.hardware.gatekeeper.cf_remote \\
  com.android.hardware.gatekeeper.nonsecure \\
""",
    """# Gatekeeper
ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_PACKAGES += com.android.hardware.gatekeeper.cf_remote
endif
PRODUCT_PACKAGES += com.android.hardware.gatekeeper.nonsecure
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """PRODUCT_PACKAGES += \\
\tcom.android.hardware.keymint.rust_cf_remote \\
\tcom.android.hardware.keymint.rust_nonsecure \\
\tcom.android.hardware.keymint.rust_cf_guest_trusty_nonsecure \\
""",
    """PRODUCT_PACKAGES += com.android.hardware.keymint.rust_nonsecure
ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_PACKAGES += \\
\tcom.android.hardware.keymint.rust_cf_remote \\
\tcom.android.hardware.keymint.rust_cf_guest_trusty_nonsecure
endif
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """# Tetheroffload HAL
#
PRODUCT_PACKAGES += \\
    com.android.hardware.tetheroffload
""",
    """ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
# Tetheroffload HAL
PRODUCT_PACKAGES += \\
    com.android.hardware.tetheroffload
endif
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """# Until we support adb keys on user builds, and fix logcat over serial,
# spawn adbd by default without authorization for "adb logcat"
ifeq ($(TARGET_BUILD_VARIANT),user)
PRODUCT_PRODUCT_PROPERTIES += \\
    ro.adb.secure=0

PRODUCT_PACKAGES += \\
    logpersist.start

PRODUCT_ARTIFACT_PATH_REQUIREMENT_ALLOWED_LIST += \\
    $(TARGET_COPY_OUT_SYSTEM)/bin/logcatd \\
    $(TARGET_COPY_OUT_SYSTEM)/bin/logpersist.cat \\
    $(TARGET_COPY_OUT_SYSTEM)/bin/logpersist.start \\
    $(TARGET_COPY_OUT_SYSTEM)/bin/logpersist.stop \\
    $(TARGET_COPY_OUT_SYSTEM)/etc/init/logcatd.rc
endif
""",
    """# Cuttlefish user builds intentionally open adbd for emulator diagnostics.
# Hyper-V release builds use the host bridge and keep this path closed.
ifeq ($(TARGET_BUILD_VARIANT),user)
ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_PRODUCT_PROPERTIES += \\
    ro.adb.secure=0

PRODUCT_PACKAGES += \\
    logpersist.start

PRODUCT_ARTIFACT_PATH_REQUIREMENT_ALLOWED_LIST += \\
    $(TARGET_COPY_OUT_SYSTEM)/bin/logcatd \\
    $(TARGET_COPY_OUT_SYSTEM)/bin/logpersist.cat \\
    $(TARGET_COPY_OUT_SYSTEM)/bin/logpersist.start \\
    $(TARGET_COPY_OUT_SYSTEM)/bin/logpersist.stop \\
    $(TARGET_COPY_OUT_SYSTEM)/etc/init/logcatd.rc
endif
endif
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """PRODUCT_VENDOR_PROPERTIES += \\
    tombstoned.max_tombstone_count=100 \\
    ro.carrier=unknown \\
    ro.com.android.dataroaming?=false \\
    ro.hardware.virtual_device=1 \\
    ro.logd.size=1M \\
    wifi.interface=wlan0 \\
    wifi.direct.interface=p2p-dev-wlan0 \\
    persist.sys.zram_enabled=1 \\
""",
    """PRODUCT_VENDOR_PROPERTIES += \\
    tombstoned.max_tombstone_count=100 \\
    ro.carrier=unknown \\
    ro.com.android.dataroaming?=false \\
    ro.hardware.virtual_device=1 \\
    ro.logd.size=1M \\
    persist.sys.zram_enabled=1 \\
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """# Below is a list of properties we probably should get rid of.
PRODUCT_VENDOR_PROPERTIES += \\
    wlan.driver.status=ok
""",
    """# Below is a list of properties we probably should get rid of.
ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_VENDOR_PROPERTIES += \\
    wlan.driver.status=ok
endif
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """PRODUCT_COPY_FILES += \\
    frameworks/av/media/libstagefright/data/media_codecs_google_audio.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_google_audio.xml \\
    frameworks/av/media/libstagefright/data/media_codecs_google_telephony.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_google_telephony.xml \\
    frameworks/native/data/etc/android.hardware.ethernet.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.ethernet.xml \\
    frameworks/native/data/etc/android.hardware.usb.host.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.host.xml \\
    frameworks/native/data/etc/android.hardware.wifi.direct.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.direct.xml \\
    frameworks/native/data/etc/android.hardware.wifi.passpoint.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.passpoint.xml \\
    frameworks/native/data/etc/android.hardware.wifi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.xml \\
    frameworks/native/data/etc/android.software.credentials.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.credentials.xml \\
    frameworks/native/data/etc/android.software.ipsec_tunnels.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.ipsec_tunnels.xml \\
    frameworks/native/data/etc/android.software.verified_boot.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.verified_boot.xml \\
""",
    """PRODUCT_COPY_FILES += \\
    frameworks/av/media/libstagefright/data/media_codecs_google_audio.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_google_audio.xml \\
    frameworks/av/media/libstagefright/data/media_codecs_google_telephony.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_google_telephony.xml \\
    frameworks/native/data/etc/android.hardware.ethernet.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.ethernet.xml \\
    frameworks/native/data/etc/android.software.credentials.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.credentials.xml \\
    frameworks/native/data/etc/android.software.ipsec_tunnels.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.ipsec_tunnels.xml \\
    frameworks/native/data/etc/android.software.verified_boot.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.verified_boot.xml

ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_COPY_FILES += \\
    frameworks/native/data/etc/android.hardware.usb.host.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.host.xml \\
    frameworks/native/data/etc/android.hardware.wifi.direct.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.direct.xml \\
    frameworks/native/data/etc/android.hardware.wifi.passpoint.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.passpoint.xml \\
    frameworks/native/data/etc/android.hardware.wifi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.xml
endif
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """# NPU HAL
#
PRODUCT_PACKAGES += \\
    com.android.hardware.npu.cf

# Indicates that Cuttlefish has NPU support
PRODUCT_COPY_FILES += \\
    frameworks/native/data/etc/android.hardware.npu.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.npu.xml

# USB
PRODUCT_PACKAGES += \\
    com.android.hardware.usb
""",
    """ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
# NPU HAL
#
PRODUCT_PACKAGES += \\
    com.android.hardware.npu.cf

# Indicates that Cuttlefish has NPU support
PRODUCT_COPY_FILES += \\
    frameworks/native/data/etc/android.hardware.npu.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.npu.xml

# USB
PRODUCT_PACKAGES += \\
    com.android.hardware.usb
endif
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """# wifi
# Add com.android.hardware.wifi for android.hardware.wifi-service
PRODUCT_PACKAGES += com.android.hardware.wifi
# Add com.google.cf.wifi and com.google.cf.wpa_supplicant for hostapd and wpa_supplicant
PRODUCT_PACKAGES += com.google.cf.wifi
PRODUCT_PACKAGES += com.google.cf.wpa_supplicant
# TODO(b/294888357) remove the ramdisk version once mac80211 is removed from first stage init.
PRODUCT_PACKAGES += wifi-regulatory-fw \\
    wifi-regulatory-fw.vendor_ramdisk
""",
    """# wifi
ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
# Add com.android.hardware.wifi for android.hardware.wifi-service
PRODUCT_PACKAGES += com.android.hardware.wifi
# Add com.google.cf.wifi and com.google.cf.wpa_supplicant for hostapd and wpa_supplicant
PRODUCT_PACKAGES += com.google.cf.wifi
PRODUCT_PACKAGES += com.google.cf.wpa_supplicant
# TODO(b/294888357) remove the ramdisk version once mac80211 is removed from first stage init.
PRODUCT_PACKAGES += wifi-regulatory-fw \\
    wifi-regulatory-fw.vendor_ramdisk
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """PRODUCT_PACKAGES += \\
    CuttlefishTetheringOverlay \\
    CuttlefishWifiOverlay

# Host packages to install
""",
    """PRODUCT_PACKAGES += \\
    CuttlefishTetheringOverlay \\
    CuttlefishWifiOverlay
endif

# Host packages to install
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """# Start fingerprint virtual HAL process
PRODUCT_VENDOR_PROPERTIES += ro.vendor.fingerprint_virtual_hal_start=true
""",
    """# Start fingerprint virtual HAL process
ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
PRODUCT_VENDOR_PROPERTIES += ro.vendor.fingerprint_virtual_hal_start=true
endif
""",
)
replace(
    "device/google/cuttlefish/shared/device.mk",
    """# Enable adb debugging
PRODUCT_PACKAGES += set_adb

#
# virtio-media utils
#
PRODUCT_PACKAGES += \\
    v4l2-ctl \\
    v4l2-compliance
""",
    """ifeq ($(filter aosp_hyperv_x86_64 aosp_whp_x86_64,$(TARGET_PRODUCT)),)
# Enable adb debugging
PRODUCT_PACKAGES += set_adb

# virtio-media utils
PRODUCT_PACKAGES += \\
    v4l2-ctl \\
    v4l2-compliance
endif
""",
)
