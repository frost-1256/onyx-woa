#!/usr/bin/env bash
# Flash ONLY the 260 MiB FAT32 ESP (esp.simg — with updated BCD + S:\mali\ driver payload)
# onto Fire HD 8 microSD (mmc 1 ONLY — NEVER touches win or internal eMMC mmc 0!)
# and immediately RAM-boot onyx-woa-hv.bin + ONYX64_EFI.fd!
set -euo pipefail
export PATH="/home/spring/.nix-profile/bin:$PATH"

ROOT=/home/spring/onyx-woa
ESP="$ROOT/out/flash/esp.simg"
[ -f "$ESP" ] || { echo "ERROR: missing $ESP" >&2; exit 1; }

echo "=== Waiting for onyx U-Boot fastboot (18d1:4ee0) ==="
s=$(date +%s)
until grep -lq 4ee0 /sys/bus/usb/devices/*/idProduct 2>/dev/null; do
  [ $(($(date +%s) - s)) -lt 300 ] || { echo "Timed out waiting for U-Boot fastboot" >&2; exit 1; }
  sleep 1
done
sleep 1
echo "Found U-Boot fastboot!"

timeout 60 fastboot oem run:"mmc dev 1"
echo "=== Flashing esp (testsigning BCD + S:\mali\ WDDM 2.0 driver) ==="
fastboot flash esp "$ESP"

exec "$ROOT/scripts/ramboot-woa-sd.sh"
