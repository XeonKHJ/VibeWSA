TARGET_KERNEL_USE := 6.18
TARGET_KERNEL_PATH := vendor/wsa/wsa_hyperv_x86_64/kernel/kernel-6.18
RAMDISK_KERNEL_MODULES :=
BOARD_HAVE_BLUETOOTH := false

include device/google/cuttlefish/vsoc_x86_64_only/BoardConfig.mk
BOARD_VENDOR_SEPOLICY_DIRS := $(filter-out \
    device/google/cuttlefish/shared/graphics/sepolicy, \
    $(BOARD_VENDOR_SEPOLICY_DIRS))

TARGET_BOARD_PLATFORM := wsa_hyperv_x86_64
TARGET_BOOTLOADER_BOARD_NAME := wsa_hyperv
BOARD_VENDOR_SEPOLICY_DIRS += vendor/wsa/wsa_hyperv_x86_64/sepolicy
SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += vendor/wsa/wsa-bridge/sepolicy
WSA_VULKAN_DRIVER := pastel
ifneq ($(filter 1 true,$(WSA_GPU_P)),)
WSA_VULKAN_DRIVER := nexus
endif

BOARD_VENDOR_RAMDISK_KERNEL_MODULES :=
BOARD_VENDOR_RAMDISK_KERNEL_MODULES_OPTIONS_FILE :=

BOARD_KERNEL_CMDLINE := $(filter-out binder.impl=rust,$(BOARD_KERNEL_CMDLINE))
BOARD_BOOTCONFIG := $(filter-out androidboot.hardware=cutf_cvm,$(BOARD_BOOTCONFIG))
BOARD_KERNEL_CMDLINE += \
    binder.impl=cpp \
    console=ttyS0,115200n8 \
    earlyprintk=ttyS0,115200

BOARD_BOOTCONFIG += \
    androidboot.hardware=wsa_hyperv \
    androidboot.boot_devices=LNXSYSTM:00/LNXSYBUS:00/ACPI0004:00/MSFT1000:00 \
    androidboot.force_normal_boot=1 \
    androidboot.fstab_suffix=wsa_hyperv \
    androidboot.slot_suffix=_a \
    androidboot.ddr_size=4096MB \
    androidboot.serialno=wsa-hyperv \
    androidboot.lcd_density=320 \
    androidboot.hw_timeout_multiplier=3 \
    androidboot.enable_bootanimation=0 \
    androidboot.setupwizard_mode=disabled \
    androidboot.audio.tinyalsa.ignore_output=true \
    androidboot.audio.tinyalsa.simulate_input=true \
    androidboot.hypervisor.version=hyperv \
    androidboot.hypervisor.vm.supported=1 \
    androidboot.hypervisor.protected_vm.supported=0 \
    androidboot.vendor.apex.com.android.hardware.keymint=com.android.hardware.keymint.rust_nonsecure \
    androidboot.vendor.apex.com.android.hardware.gatekeeper=com.android.hardware.gatekeeper.nonsecure \
    androidboot.vendor.apex.com.android.hardware.weaver=none \
    androidboot.vendor.apex.com.android.hardware.strongbox=none \
    androidboot.vendor.apex.com.android.hardware.secure_element=com.android.hardware.secure_element_jcardsim \
    androidboot.vendor.apex.com.android.hardware.graphics.composer=com.android.hardware.graphics.composer.drm_hwcomposer \
    androidboot.vendor.apex.com.google.emulated.camera.provider.hal=com.google.emulated.camera.provider.hal \
    androidboot.cpuvulkan.version=4206595 \
    androidboot.hardware.gralloc=minigbm \
    androidboot.hardware.hwcomposer=drm_hwcomposer \
    androidboot.hardware.hwcomposer.display_finder_mode=drm \
    androidboot.hardware.hwcomposer.display_framebuffer_format=rgba \
    androidboot.hardware.egl=angle \
    androidboot.hardware.vulkan=$(WSA_VULKAN_DRIVER) \
    androidboot.opengles.version=196609

BOARD_RECOVERYIMAGE_PARTITION_SIZE :=
