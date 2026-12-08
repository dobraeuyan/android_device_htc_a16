WITH_ADB_INSECURE := true

$(call inherit-product, $(SRC_TARGET_DIR)/product/full_base_telephony.mk)

$(call inherit-product, device/qcom/msm8909-common/ril.mk)
$(call inherit-product, device/htc/a16/ril.mk)
$(call inherit-product, vendor/qcom/msm8909-common/msm8909-ril-vendor.mk)

$(call inherit-product, device/htc/a16/a16.mk)

$(call inherit-product, vendor/lineage/config/common_full_phone.mk)

PRODUCT_GMS_CLIENTID_BASE := android-htc
PRODUCT_NAME := lineage_a16
PRODUCT_DEVICE := a16
PRODUCT_BRAND := htc
PRODUCT_MANUFACTURER := HTC
PRODUCT_MODEL := HTC Desire 530

PRODUCT_BUILD_PROP_OVERRIDES += \
    PRIVATE_BUILD_DESC="1.01.617.27 CL766079 release-keys"

BUILD_FINGERPRINT := htc/a16ul_00617/htc_a16ul:6.0.1/MMB29M/766079.27:user/release-keys
