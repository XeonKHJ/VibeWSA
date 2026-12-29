PRODUCT_MAKEFILES := \
    aosp_hyperv_x86_64:$(LOCAL_DIR)/wsa_hyperv_x86_64/aosp_hyperv_x86_64.mk \
    aosp_whp_x86_64:$(LOCAL_DIR)/wsa_whp_x86_64/aosp_whp_x86_64.mk

COMMON_LUNCH_CHOICES := \
    aosp_hyperv_x86_64-cp4a-userdebug \
    aosp_hyperv_x86_64-cp4a-user \
    aosp_whp_x86_64-cp4a-userdebug \
    aosp_whp_x86_64-cp4a-user
