#!/bin/sh
# Flash the shim to slot B via fastboot and boot it once.
# Usage: flash-b.sh <image>
set -e
IMG="$1"
[ -n "$IMG" ] || { echo "usage: $0 <image>"; exit 2; }
adb -s 13016374AF000229 reboot bootloader
for i in $(seq 1 60); do
    if fastboot devices | grep -q .; then break; fi
    sleep 1
done
fastboot devices
fastboot flash boot_b "$IMG"
fastboot --set-active=b
fastboot reboot
