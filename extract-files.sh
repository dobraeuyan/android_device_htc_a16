#!/bin/bash
#
# Copyright (C) 2016 The CyanogenMod Project
# Copyright (C) 2017-2020 The LineageOS Project
#
# SPDX-License-Identifier: Apache-2.0

set -e

DEVICE=a16
VENDOR=htc

MY_DIR="${BASH_SOURCE%/*}"
if [[ ! -d "$MY_DIR" ]]; then MY_DIR="$PWD"; fi

LINEAGE_ROOT="$MY_DIR"/../../..

HELPER="$LINEAGE_ROOT"/vendor/lineage/build/tools/extract_utils.sh
if [ ! -f "$HELPER" ]; then
    echo "Unable to find helper script at $HELPER"
    exit 1
fi
. "$HELPER"

function blob_fixup() {
    case "$1" in
        vendor/bin/qseecomd | \
        vendor/lib/libmmcamera2_sensor_modules.so)
            sed -i 's|liblog\.so|libhlg\.so|g' "$2"
            ;;

        vendor/bin/rmt_storage_htc | \
        vendor/lib/libtime_genoff.so)
            sed -i 's|libc++\.so|libhlg\.so|g' "$2"
            ;;

        vendor/lib/libcneapiclient.so | \
        vendor/lib/libcnefeatureconfig.so | \
        vendor/lib/libstlport.so)
            sed -i 's|libstdc++\.so\x00|libhlg.so\x00\x00\x00\x00|g' "$2"
            ;;

        vendor/lib/libawb_calibration.so)
            sed -i 's|libui\.so\x00|libc.so\x00\x00|g' "$2"
            sed -i 's|libutils\.so\x00|libc.so\x00\x00\x00\x00\x00|g' "$2"
            sed -i 's|libbinder\.so\x00|libc.so\x00\x00\x00\x00\x00\x00|g' "$2"
            sed -i 's|libmedia\.so\x00|libc.so\x00\x00\x00\x00\x00|g' "$2"
            sed -i 's|libgui\.so\x00|libc.so\x00\x00\x00|g' "$2"
            sed -i 's|libcamera_client\.so\x00|libc.so\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00|g' "$2"
            ;;
    esac
}

while [ "$1" != "" ]; do
    case $1 in
        -n | --no-cleanup )     CLEAN_VENDOR=false
                                ;;
        -s | --section )        shift
                                SECTION=$1
                                CLEAN_VENDOR=false
                                ;;
        * )                     SRC=$1
                                ;;
    esac
    shift
done

if [ -z "$SRC" ]; then
    SRC=adb
fi

setup_vendor "$DEVICE" "$VENDOR" "$LINEAGE_ROOT" false "$CLEAN_VENDOR"

extract "$MY_DIR"/proprietary-files.txt "$SRC" "$SECTION"

"$MY_DIR"/setup-makefiles.sh
