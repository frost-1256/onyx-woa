#!/usr/bin/env bash
# Deploy EL2 HV, UEFI FD, WDI Wi-Fi (mtk6631w), NDIS backup, and Bluetooth (mtk6631b)
# onto the Fire HD 8 microSD ESP (/dev/mmcblk1p1 -> S:) over Kali SSH.
set -euo pipefail

WOA_ROOT=/home/spring/onyx-woa
KALI_HOST="${KALI_HOST:-kali@192.168.1.18}"
SSH_KEY="/home/spring/onyx-kali/out/kali_id_ed25519"
SSH_OPTS=(-i "$SSH_KEY" -o StrictHostKeyChecking=no -o ConnectTimeout=5)

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT

mkdir -p "$STAGE/woa/wifi" "$STAGE/woa/wifi_bak" "$STAGE/woa/bt"
cp "$WOA_ROOT/out/onyx-woa-hv.bin" "$STAGE/woa/"
cp "$WOA_ROOT/out/ONYX64_EFI.fd"   "$STAGE/woa/"

for f in mtk6631w.sys mtk6631w.inf mtk6631w.cat mtk6631w-test.cer onyxwifi.exe; do
  [ -f "$WOA_ROOT/out/mtk6631w/$f" ] && cp "$WOA_ROOT/out/mtk6631w/$f" "$STAGE/woa/wifi/"
  [ -f "$WOA_ROOT/out/mtk6631w_ndis_bak/$f" ] && cp "$WOA_ROOT/out/mtk6631w_ndis_bak/$f" "$STAGE/woa/wifi_bak/"
done
for f in mtk6631b.sys mtk6631b.inf mtk6631b.cat mtk6631b-test.cer onyxbt.exe; do
  [ -f "$WOA_ROOT/out/mtk6631b/$f" ] && cp "$WOA_ROOT/out/mtk6631b/$f" "$STAGE/woa/bt/"
done

# Short Windows helper batch files on S:\
cat <<'EOF' | sed 's/$/\r/' > "$STAGE/w.bat"
@echo off
setlocal enabledelayedexpansion
echo === Onyx MT6631 WDI Wi-Fi Driver Installer ===
if exist S:\woa\wifi\mtk6631w-test.cer (
  certutil -addstore Root S:\woa\wifi\mtk6631w-test.cer
  certutil -addstore TrustedPublisher S:\woa\wifi\mtk6631w-test.cer
)
copy /Y S:\woa\wifi\onyxwifi.exe C:\Windows\System32\onyxwifi.exe
if exist S:\woa\fw\WIFI_RAM_CODE_soc1_0_1a_1.bin (
  copy /Y S:\woa\fw\WIFI_RAM_CODE_soc1_0_1a_1.bin C:\Windows\System32\drivers\WIFI_RAM_CODE_soc1_0_1a_1.bin
)
set LAST_OEM=
for /f "tokens=1,* delims=:" %%A in ('pnputil /enum-drivers') do (
  echo(%%B | findstr /i "oem" >nul && set "LAST_OEM=%%B"
  echo(%%B | findstr /i "mtk6631w.inf" >nul && (
    for /f "tokens=1" %%C in ("!LAST_OEM!") do pnputil /delete-driver %%C /uninstall /force
  )
)
pnputil /add-driver S:\woa\wifi\mtk6631w.inf /install
pnputil /scan-devices
timeout /t 3 >nul
onyxwifi status
onyxwifi log
EOF

cat <<'EOF' | sed 's/$/\r/' > "$STAGE/b.bat"
@echo off
setlocal enabledelayedexpansion
echo === Onyx MT6631 Bluetooth Driver Installer ===
if exist S:\woa\bt\mtk6631b-test.cer (
  certutil -addstore Root S:\woa\bt\mtk6631b-test.cer
  certutil -addstore TrustedPublisher S:\woa\bt\mtk6631b-test.cer
)
copy /Y S:\woa\bt\onyxbt.exe C:\Windows\System32\onyxbt.exe
set LAST_OEM=
for /f "tokens=1,* delims=:" %%A in ('pnputil /enum-drivers') do (
  echo(%%B | findstr /i "oem" >nul && set "LAST_OEM=%%B"
  echo(%%B | findstr /i "mtk6631b.inf" >nul && (
    for /f "tokens=1" %%C in ("!LAST_OEM!") do pnputil /delete-driver %%C /uninstall /force
  )
)
pnputil /add-driver S:\woa\bt\mtk6631b.inf /install
pnputil /scan-devices
timeout /t 2 >nul
onyxbt status
onyxbt log
EOF

cat <<'EOF' | sed 's/$/\r/' > "$STAGE/wbak.bat"
@echo off
setlocal enabledelayedexpansion
echo === Rollback to NDIS 6.30 mtk6631w Backup ===
if exist S:\woa\wifi_bak\mtk6631w-test.cer (
  certutil -addstore Root S:\woa\wifi_bak\mtk6631w-test.cer
  certutil -addstore TrustedPublisher S:\woa\wifi_bak\mtk6631w-test.cer
)
copy /Y S:\woa\wifi_bak\onyxwifi.exe C:\Windows\System32\onyxwifi.exe
set LAST_OEM=
for /f "tokens=1,* delims=:" %%A in ('pnputil /enum-drivers') do (
  echo(%%B | findstr /i "oem" >nul && set "LAST_OEM=%%B"
  echo(%%B | findstr /i "mtk6631w.inf" >nul && (
    for /f "tokens=1" %%C in ("!LAST_OEM!") do pnputil /delete-driver %%C /uninstall /force
  )
)
pnputil /add-driver S:\woa\wifi_bak\mtk6631w.inf /install
pnputil /scan-devices
EOF

printf '@onyxbt status\r\n@echo.\r\n@onyxbt log\r\n' > "$STAGE/btl.bat"
printf '@onyxwifi status\r\n@echo.\r\n@onyxwifi log\r\n' > "$STAGE/l.bat"
printf '@onyxwifi prevlog\r\n' > "$STAGE/p.bat"
printf '@shutdown /r /t 0\r\n' > "$STAGE/r.bat"

echo "=== Uploading stage bundle to $KALI_HOST ==="
tar -C "$STAGE" -cf - . | ssh "${SSH_OPTS[@]}" "$KALI_HOST" \
  "echo 1234 | sudo -S bash -c 'mkdir -p /mnt/esp && mountpoint -q /mnt/esp || mount /dev/mmcblk1p1 /mnt/esp; tar -C /mnt/esp -xmf - --no-same-owner --no-same-permissions; sync; ls -la /mnt/esp/woa /mnt/esp/woa/wifi /mnt/esp/woa/bt; umount /mnt/esp'"
echo "=== Kali deploy complete! ==="
