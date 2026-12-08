#!/vendor/bin/sh

SYSNODE=/sys/devices/platform/soc/a000000.qcom,wcnss-wlan/wcnss_mac_addr
if [ ! -f "$SYSNODE" ]; then
    exit 0
fi

MAC=$(sed -n 's/^macaddr=\([0-9a-fA-F:]*\).*/\1/p' /proc/calibration)
if [ -z "$MAC" ]; then
    exit 0
fi

printf '%s\n' "$MAC" > "$SYSNODE"
