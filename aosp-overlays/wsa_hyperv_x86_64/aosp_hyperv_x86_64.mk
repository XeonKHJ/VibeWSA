CF_VENDOR_NO_UWB := true
CF_VENDOR_NO_THREADNETWORK := true
LOCAL_SENSOR_FILE_OVERRIDES := true
LOCAL_SENSOR_PRODUCT_PACKAGE := android.hardware.sensors-service.example
LOCAL_ENABLE_LIGHT := false
LOCAL_ENABLE_OEMLOCK := false
TARGET_DISABLE_BIOMETRICS_FACE := true

$(call inherit-product, device/google/cuttlefish/vsoc_x86_64_only/phone/aosp_cf.mk)
$(call soong_config_set_bool,cuttlefish_config,use_general_files,false)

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

PRODUCT_VENDOR_PROPERTIES += \
    ro.frp.pst=/dev/block/by-name/frp \
    ro.vendor.wsa.platform=hyperv \
    ro.radio.noril=1

PRODUCT_PRODUCT_PROPERTIES += \
    persist.adb.tcp.port=5555 \
    ro.adb.secure=0 \
    ro.lockscreen.disable.default=true

PRODUCT_SOONG_ONLY := true
PRODUCT_SOONG_INCREMENTAL_ANALYSIS := true
