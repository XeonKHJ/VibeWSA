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

$(call inherit-product, device/google/cuttlefish/vsoc_x86_64_only/phone/aosp_cf.mk)
$(call soong_config_set_bool,cuttlefish_config,use_general_files,false)
$(call soong_config_set_bool,cuttlefish_config,wsa_trimmed,true)
$(call soong_config_set_bool,wsa_platform,hyperv,true)

PRODUCT_NAME := aosp_hyperv_x86_64
PRODUCT_DEVICE := wsa_hyperv_x86_64
PRODUCT_MANUFACTURER := WSA
PRODUCT_BRAND := Android
PRODUCT_MODEL := WSA Hyper-V x86_64

PRODUCT_PACKAGES := $(filter-out \
    device_google_cuttlefish_shared_config_init_vendor_rc \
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
    fstab.wsa_hyperv \
    fstab.wsa_hyperv.vendor_ramdisk \
    wsa_hyperv_init_vendor_rc \
    wsa_hyperv_ueventd_rc \
    WsaBridge

PRODUCT_COPY_FILES += \
    vendor/wsa/wsa_hyperv_x86_64/wsa_excluded_hardware.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/wsa_excluded_hardware.xml

PRODUCT_VENDOR_PROPERTIES += \
    ro.frp.pst=/dev/block/by-name/frp \
    ro.vendor.wsa.platform=hyperv \
    ro.radio.noril=1

ifneq ($(filter 1 true,$(WSA_GPU_P)),)
PRODUCT_PACKAGES := $(filter-out com.google.cf.vulkan.pastel,$(PRODUCT_PACKAGES))
PRODUCT_PACKAGES += \
    libdxg \
    vulkan.nexus \
    libigc \
    libigdgmm64 \
    libigdgmm2A_64 \
    libigdgmmstagingA_64 \
    android.hardware.vulkan.compute-0.prebuilt.xml \
    android.hardware.vulkan.level-1.prebuilt.xml \
    android.hardware.vulkan.version-1_3.prebuilt.xml \
    android.software.opengles.deqp.level-latest.prebuilt.xml \
    android.software.vulkan.deqp.level-latest.prebuilt.xml
PRODUCT_VENDOR_PROPERTIES += ro.vendor.wsa.gpu_p=1
endif

PRODUCT_PRODUCT_PROPERTIES += \
    ro.lockscreen.disable.default=true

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
