#!/usr/bin/env bash
# Flash Windows 10 IoT Enterprise LTSC 2021 ARM64 (2-partition GPT: esp + win)
# onto Fire HD 8 microSD (mmc 1 ONLY — NEVER touches internal eMMC mmc 0!) via U-Boot fastboot.
set -euo pipefail
export PATH="/home/spring/.nix-profile/bin:$PATH"

ROOT=/home/spring/onyx-woa
FLASH="$ROOT/out/flash"
BOOT_NOW=0
UPDATE_ONLY=0
for arg in "$@"; do
  case "$arg" in
    --boot) BOOT_NOW=1 ;;
    --update) UPDATE_ONLY=1 ;;
    *) echo "Usage: $0 [--boot] [--update]" >&2; exit 1 ;;
  esac
done

for f in "$FLASH/esp.simg" "$FLASH/win.simg"; do
  [ -f "$f" ] || { echo "ERROR: missing $f" >&2; exit 1; }
done

echo "=== [1/4] Waiting for onyx U-Boot fastboot (18d1:4ee0) ==="
s=$(date +%s)
until grep -lq 4ee0 /sys/bus/usb/devices/*/idProduct 2>/dev/null; do
  [ $(($(date +%s) - s)) -lt 300 ] || { echo "Timed out waiting for U-Boot fastboot" >&2; exit 1; }
  sleep 1
done
sleep 1
echo "Found U-Boot fastboot!"

run_uboot() {
  echo "> $1"
  timeout 60 fastboot oem run:"$1"
}

echo "=== [2/4] Initializing microSD (mmc 1 ONLY — eMMC mmc 0 untouched) ==="
run_uboot "mmc dev 1"
run_uboot "mmc info"

if [ "$UPDATE_ONLY" = 0 ]; then
  echo "=== [3/4] Writing 2-partition Windows 10 ARM64 GPT (esp + win) to microSD (mmc 1) ==="
  G1='uuid_disk=7a4e91c2-3b60-4d18-9e52-81c4f0a36d21;name=esp,start=1MiB,size=260MiB,type=c12a7328-f81f-11d2-ba4b-00a0c93ec93b,uuid=2e94c8a1-6d53-4b70-a119-5f3b8c2d4e01'
  G2='name=win,size=-,type=ebd0a0a2-b9e5-4433-87c0-68b6b72699c7,uuid=8c17f4d2-9a3e-4e85-b640-7d2a1e9f5c02'
  run_uboot "setenv g1 \"$G1\""
  run_uboot "setenv g2 \"$G2\""
  run_uboot 'setenv woa_gpt "${g1};${g2}"'
  run_uboot 'mmc dev 1 && gpt write mmc 1 ${woa_gpt}'
  run_uboot "mmc dev 1 && part list mmc 1"

  echo "=== [4/4] Flashing Windows 10 IoT Enterprise ARM64 partitions to microSD (mmc 1) ==="
  echo "  [1/2] esp (FAT32 EFI System Partition)..."
  fastboot flash esp "$FLASH/esp.simg"
else
  echo "=== [3/4] --update mode: keeping GPT + esp, reflashing win ==="
fi

echo "  [2/2] win (Windows 10 IoT Enterprise LTSC 2021 ARM64, -S 200M)..."
fastboot -S 200M flash win "$FLASH/win.simg"

echo ""
echo "=================================================================="
echo "  Windows 10 IoT Enterprise ARM64 microSD flash complete! (eMMC untouched)"
echo "=================================================================="

if [ "$BOOT_NOW" = 1 ]; then
  exec "$ROOT/scripts/ramboot-woa-sd.sh"
else
  echo "Next: run $ROOT/scripts/ramboot-woa-sd.sh to boot!"
fi
