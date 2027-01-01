CF_VENDOR_NO_UWB := true
CF_VENDOR_NO_THREADNETWORK := true
LOCAL_SENSOR_FILE_OVERRIDES := true
LOCAL_SENSOR_PRODUCT_PACKAGE := android.hardware.sensors-service.example
LOCAL_ENABLE_LIGHT := false
LOCAL_ENABLE_OEMLOCK := false
LOCAL_ENABLE_CONFIRMATIONUI := false
LOCAL_ENABLE_INIT_DEV_CONFIG := false
TARGET_DISABLE_BIOMETRICS_FACE := true
TARGET_NO_TELEPHONY := true
TARGET_USES_CF_RILD := false
LOCAL_USE_VENDOR_AUDIO_CONFIGURATION := true

$(call inherit-product, device/google/cuttlefish/vsoc_x86_64_only/phone/aosp_cf.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/large_screen_common.mk)
$(call inherit-product, hardware/interfaces/audio/aidl/default/audio_effects.mk)
$(call soong_config_set_bool,cuttlefish_config,use_general_files,false)
$(call soong_config_set_bool,cuttlefish_config,use_audio_policy,false)
$(call soong_config_set_bool,cuttlefish_config,wsa_trimmed,true)
$(call soong_config_set_bool,cvd,use_vulkan_pastel,false)
$(call soong_config_set_bool,wsa_platform,whp,true)

PRODUCT_NAME := aosp_whp_x86_64
PRODUCT_DEVICE := wsa_whp_x86_64
PRODUCT_MANUFACTURER := WSA
PRODUCT_BRAND := Android
PRODUCT_MODEL := WSA WHP x86_64
PRODUCT_CHARACTERISTICS := tablet,nosdcard

PRODUCT_PACKAGES := $(filter-out \
    device_google_cuttlefish_shared_config_init_vendor_rc \
    device_google_cuttlefish_shared_config_audio_policy \
    device_google_cuttlefish_shared_config_media_codecs \
    android.hardware.media.c2-service-cuttlefish \
    socket_vsock_proxy \
    fstab.cf.f2fs.hctr2 \
    fstab.cf.f2fs.hctr2.vendor_ramdisk \
    fstab.cf.f2fs.cts \
    fstab.cf.f2fs.cts.vendor_ramdisk \
    fstab.cf.ext4.hctr2 \
    fstab.cf.ext4.hctr2.vendor_ramdisk \
    fstab.cf.ext4.cts \
    fstab.cf.ext4.cts.vendor_ramdisk, \
    $(PRODUCT_PACKAGES))

PRODUCT_PACKAGES += \
    fstab.wsa_whp \
    fstab.wsa_whp.vendor_ramdisk \
    wsa_whp_init_vendor_rc \
    wsa_whp_ueventd_rc \
    wsa_whp_audio_policy_cfg \
    wsa_whp_primary_audio_policy_cfg \
    android.hardware.media.c2-service-wsa \
    wsa_whp_media_codecs_xml \
    wsa_whp_media_codecs_perf_xml \
    android.hardware.camera.provider-V1-wsa-service \
    wsa_whp_overlay_frameworks_base_core \
    wsa_whp_overlay_settings \
    androidx.window.extensions \
    androidx.window.sidecar \
    WsaBridge

PRODUCT_COPY_FILES += \
    vendor/wsa/wsa_whp_x86_64/wsa_excluded_hardware.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/wsa_excluded_hardware.xml

PRODUCT_VENDOR_PROPERTIES += \
    ro.frp.pst=/dev/block/by-name/frp \
    ro.vendor.wsa.platform=whp \
    ro.vendor.disable_rename_eth0=1 \
    ro.radio.noril=1

PRODUCT_PRODUCT_PROPERTIES += \
    ro.lockscreen.disable.default=true \
    persist.sys.zram_enabled=1 \
    persist.wm.extensions.enabled=true \
    persist.wm.extensions.activity_embedding_guard_with_android_15=false \
    persist.settings.large_screen_opt.enabled=true

ifeq ($(WSA_ENABLE_ARM64_TRANSLATION),1)
PRODUCT_PRODUCT_PROPERTIES += \
    ro.product.product.cpu.abilist=x86_64,arm64-v8a \
    ro.product.product.cpu.abilist64=x86_64,arm64-v8a \
    ro.product.product.cpu.abilist32= \
    ro.product.cpu.abilist=x86_64,arm64-v8a \
    ro.product.cpu.abilist64=x86_64,arm64-v8a \
    ro.product.cpu.abilist32= \
    ro.dalvik.vm.isa.arm64=x86_64 \
    ro.dalvik.vm.native.bridge=libndk_translation.so \
    ro.enable.native.bridge.exec=1 \
    ro.berberis.flags=accurate-sigsegv
else
PRODUCT_PRODUCT_PROPERTIES += \
    ro.product.product.cpu.abilist=x86_64 \
    ro.product.product.cpu.abilist64=x86_64 \
    ro.product.product.cpu.abilist32= \
    ro.product.cpu.abilist=x86_64 \
    ro.product.cpu.abilist64=x86_64 \
    ro.product.cpu.abilist32= \
    ro.dalvik.vm.native.bridge=0
endif

ifeq ($(TARGET_BUILD_VARIANT),user)
PRODUCT_PRODUCT_PROPERTIES := $(filter-out \
    persist.adb.tcp.port=5555 \
    ro.adb.secure=0, \
    $(PRODUCT_PRODUCT_PROPERTIES))
$(call soong_config_set_bool,cuttlefish_config,wsa_release,true)
ifneq ($(WSA_RELEASE_CERTIFICATE),)
PRODUCT_DEFAULT_DEV_CERTIFICATE := $(WSA_RELEASE_CERTIFICATE)
endif
else
PRODUCT_PRODUCT_PROPERTIES += \
    persist.adb.tcp.port=5555 \
    ro.adb.secure=0
endif

PRODUCT_SOONG_ONLY := true
PRODUCT_SOONG_INCREMENTAL_ANALYSIS := true
