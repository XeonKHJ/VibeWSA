BOARD_HAVE_BLUETOOTH := false

include device/google/cuttlefish/vsoc_x86_64_only/BoardConfig.mk

TARGET_BOARD_PLATFORM := wsa_whp_x86_64
TARGET_BOOTLOADER_BOARD_NAME := wsa_whp
BOARD_VENDOR_SEPOLICY_DIRS += vendor/wsa/wsa_whp_x86_64/sepolicy
SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += vendor/wsa/wsa-bridge/sepolicy

BOARD_BOOTCONFIG := $(filter-out androidboot.hardware=cutf_cvm,$(BOARD_BOOTCONFIG))

BOARD_BOOTCONFIG += \
    androidboot.hardware=wsa_whp \
    androidboot.boot_devices=pci0000:00/0000:00:01.0,pci0000:00/0000:00:02.0 \
    androidboot.force_normal_boot=1 \
    androidboot.fstab_suffix=wsa_whp \
    androidboot.slot_suffix=_a \
    androidboot.ddr_size=4096MB \
    androidboot.serialno=wsa-whp \
    androidboot.lcd_density=320 \
    androidboot.hw_timeout_multiplier=3 \
    androidboot.enable_bootanimation=0 \
    androidboot.setupwizard_mode=DISABLED \
    androidboot.audio.tinyalsa.ignore_output=false \
    androidboot.audio.tinyalsa.simulate_input=false \
    androidboot.hypervisor.version=whp-crosvm \
    androidboot.hypervisor.vm.supported=0 \
    androidboot.hypervisor.protected_vm.supported=0 \
    androidboot.vendor.apex.com.android.hardware.keymint=com.android.hardware.keymint.rust_nonsecure \
    androidboot.vendor.apex.com.android.hardware.gatekeeper=com.android.hardware.gatekeeper.nonsecure \
    androidboot.vendor.apex.com.android.hardware.weaver=none \
    androidboot.vendor.apex.com.android.hardware.strongbox=none \
    androidboot.vendor.apex.com.android.hardware.secure_element=com.android.hardware.secure_element_jcardsim \
    androidboot.vendor.apex.com.android.hardware.graphics.composer=com.android.hardware.graphics.composer.ranchu \
    androidboot.vendor.apex.com.google.emulated.camera.provider.hal=com.google.emulated.camera.provider.hal \
    androidboot.cpuvulkan.version=0 \
    androidboot.hardware.gralloc=minigbm \
    androidboot.hardware.hwcomposer=ranchu \
    androidboot.hardware.hwcomposer.mode=client \
    androidboot.hardware.hwcomposer.display_finder_mode=drm \
    androidboot.hardware.hwcomposer.display_framebuffer_format=rgba \
    androidboot.hardware.guest_disable_renderer_preload=false \
    androidboot.hardware.egl=angle \
    androidboot.hardware.vulkan=ranchu \
    androidboot.hardware.gltransport=virtio-gpu-asg \
    androidboot.hardware.angle_feature_overrides_enabled=mapUnspecifiedColorSpaceToPassThrough \
    androidboot.hardware.angle_feature_overrides_disabled=exposeES32ForTesting \
    androidboot.opengles.version=196609

BOARD_RECOVERYIMAGE_PARTITION_SIZE :=
