#!/usr/bin/env bash
# Boot Windows 10 IoT Enterprise LTSC 2021 ARM64 on Fire HD 8 (onyx)
# via EL2 hypervisor (onyx-10x-hv.bin) + ARM64 UEFI (ONYX64_EFI.fd)
set -euo pipefail

WOA_ROOT=/home/spring/onyx-woa
HV_ROOT=/home/spring/onyx-win10x
FB=/home/spring/.nix-profile/bin/fastboot
HV="$WOA_ROOT/out/onyx-woa-hv.bin"
FD="$HV_ROOT/out/ONYX64_EFI.fd"
DTB=/home/spring/onyx-unixnu/uefi-onyx/Resources/DTBs/onyx.dtb

[ -f "$HV" ]  || { echo "Missing $HV"; exit 1; }
[ -f "$FD" ]  || { echo "Missing $FD"; exit 1; }
[ -f "$DTB" ] || { echo "Missing $DTB"; exit 1; }

echo "=== Waiting for onyx U-Boot fastboot (18d1:4ee0) ==="
s=$(date +%s)
until grep -lq 4ee0 /sys/bus/usb/devices/*/idProduct 2>/dev/null; do
  [ $(($(date +%s) - s)) -lt 300 ] || { echo "Timed out waiting for U-Boot fastboot" >&2; exit 1; }
  sleep 1
done
sleep 1
echo "Found U-Boot fastboot!"

"$FB" oem run:"mw.b 0x42000000 0 0x200"

HV_SZ=$(printf '0x%x' "$(stat -c%s "$HV")")
FD_SZ=$(printf '0x%x' "$(stat -c%s "$FD")")
DTB_SZ=$(printf '0x%x' "$(stat -c%s "$DTB")")

echo "=== [1/3] Staging EL2 hypervisor ($HV_SZ) -> 0x41000000 ==="
"$FB" stage "$HV"
"$FB" oem run:"cp.b 0x60400000 0x41000000 $HV_SZ"

echo "=== [2/3] Staging ARM64 UEFI ONYX64_EFI.fd ($FD_SZ) -> 0x41200000 ==="
"$FB" stage "$FD"
"$FB" oem run:"cp.b 0x60400000 0x41200000 $FD_SZ"

echo "=== [3/3] Staging onyx.dtb ($DTB_SZ) -> 0x41800000 ==="
"$FB" stage "$DTB"
"$FB" oem run:"cp.b 0x60400000 0x41800000 $DTB_SZ"

"$FB" oem run:"setenv fdt_high 0xffffffffffffffff"
"$FB" oem run:"setenv initrd_high 0xffffffffffffffff"
timeout 6 "$FB" oem run:"booti 0x41000000 - 0x41800000" || true
echo "=== Booting Windows 10 IoT Enterprise LTSC 2021 ARM64 from microSD! ==="
