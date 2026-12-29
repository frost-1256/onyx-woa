#!/usr/bin/env bash
# Deploy onyx-woa-hv.bin (and optionally ONYX64_EFI.fd / onyx.dtb) directly onto
# microSD FAT32 ESP (mmc 1:1 /woa/) via U-Boot fastboot fatwrite, then boot WoA!
set -euo pipefail

WOA_ROOT=/home/spring/onyx-woa
FB="${FB:-$(command -v fastboot || echo /home/spring/.nix-profile/bin/fastboot)}"
HV="$WOA_ROOT/out/onyx-woa-hv.bin"
FD="$WOA_ROOT/out/ONYX64_EFI.fd"
DTB="$WOA_ROOT/out/onyx.dtb"
MALI_DIR="$WOA_ROOT/out/maliwddm-arm64/maliwddm"
WIFI_DIR="$WOA_ROOT/out/mtk6631w"
BT_DIR="$WOA_ROOT/out/mtk6631b"
FW_DIR="/home/spring/onyx-kali/firmware"
UPDATE_ALL=0
UPDATE_MALI=0
UPDATE_FW=0
UPDATE_WIFI=0
UPDATE_BT=0
DO_BOOT=1

for arg in "$@"; do
  case "$arg" in
    --all)     UPDATE_ALL=1 ;;
    --mali)    UPDATE_MALI=1 ;;
    --fw)      UPDATE_FW=1 ;;
    --wifi)    UPDATE_WIFI=1 ;;
    --bt)      UPDATE_BT=1 ;;
    --no-boot) DO_BOOT=0 ;;
    *) echo "Usage: $0 [--all] [--mali] [--fw] [--wifi] [--bt] [--no-boot]" >&2; exit 2 ;;
  esac
done

[ -f "$HV" ] || { echo "Missing $HV" >&2; exit 1; }

echo "=== Waiting for onyx U-Boot fastboot (18d1:4ee0) ==="
s=$(date +%s)
until grep -lq 4ee0 /sys/bus/usb/devices/*/idProduct 2>/dev/null; do
  [ $(($(date +%s) - s)) -lt 300 ] || { echo "Timed out waiting for U-Boot fastboot" >&2; exit 1; }
  sleep 1
done
sleep 1
echo "Found U-Boot fastboot!"

deploy_file() {
  local src="$1" dst="$2"
  local sz
  sz=$(printf '0x%x' "$(stat -c%s "$src")")
  echo "=== Writing $dst ($sz) to mmc 1:1 ==="
  "$FB" stage "$src"
  "$FB" oem run:"fatwrite mmc 1:1 0x60400000 $dst $sz"
}

"$FB" oem run:"mmc dev 1"
deploy_file "$HV" "/woa/onyx-woa-hv.bin"
if [ "$UPDATE_ALL" -eq 1 ]; then
  [ -f "$FD" ]  && deploy_file "$FD"  "/woa/ONYX64_EFI.fd"
  [ -f "$DTB" ] && deploy_file "$DTB" "/woa/onyx.dtb"
fi
if [ "$UPDATE_MALI" -eq 1 ] && [ -d "$MALI_DIR" ]; then
  "$FB" oem run:"fatmkdir mmc 1:1 /mali" || true
  deploy_file "$MALI_DIR/maliwddm.sys" "/mali/maliwddm.sys"
  deploy_file "$MALI_DIR/wddm-mali-g52-test.cer" "/mali/mali.cer"
  TMP_BAT=$(mktemp)
  cat <<'EOF' | sed 's/$/\r/' > "$TMP_BAT"
@echo off
setlocal
certutil -addstore Root S:\mali\mali.cer
certutil -addstore TrustedPublisher S:\mali\mali.cer
set TGT=maliwddm_a.sys
reg query HKLM\SYSTEM\CurrentControlSet\Services\maliwddm /v ImagePath | find /i "maliwddm_a.sys" >nul && set TGT=maliwddm_b.sys
set DST=C:\Windows\System32\drivers\%TGT%
echo Installing to %DST% ...
copy /Y S:\mali\maliwddm.sys "%DST%"
if errorlevel 1 (
  echo COPY FAILED! Run this script from Administrator cmd!
  pause
  exit /b 1
)
reg add HKLM\SYSTEM\CurrentControlSet\Services\maliwddm /v ImagePath /t REG_EXPAND_SZ /d "\SystemRoot\System32\drivers\%TGT%" /f
if errorlevel 1 (
  echo REG UPDATE FAILED!
  pause
  exit /b 1
)
echo SUCCESS! Switched maliwddm ImagePath to %TGT%
echo Rebooting in 3 seconds...
shutdown /r /t 3
EOF
  deploy_file "$TMP_BAT" "/mali/update.bat"
  rm -f "$TMP_BAT"
  "$FB" oem run:"fatls mmc 1:1 /mali"
fi

if [ "$UPDATE_FW" -eq 1 ] && [ -d "$FW_DIR" ]; then
  "$FB" oem run:"fatmkdir mmc 1:1 /woa/fw" || true
  for f in soc1_0_ram_mcu_1a_1_hdr.bin soc1_0_ram_bt_1a_1_hdr.bin \
           soc1_0_ram_wifi_1a_1_hdr.bin soc1_0_patch_mcu_1a_1_hdr.bin \
           WIFI_RAM_CODE_soc1_0_1a_1.bin; do
    [ -f "$FW_DIR/$f" ] && deploy_file "$FW_DIR/$f" "/woa/fw/$f"
  done
  "$FB" oem run:"fatls mmc 1:1 /woa/fw"
fi

if [ "$UPDATE_WIFI" -eq 1 ] && [ -d "$WIFI_DIR" ]; then
  "$FB" oem run:"fatmkdir mmc 1:1 /woa/wifi" || true
  for f in mtk6631w.sys mtk6631w.inf mtk6631w.cat mtk6631w-test.cer onyxwifi.exe; do
    [ -f "$WIFI_DIR/$f" ] && deploy_file "$WIFI_DIR/$f" "/woa/wifi/$f"
  done
  if [ -d "$WOA_ROOT/out/mtk6631w_ndis_bak" ]; then
    "$FB" oem run:"fatmkdir mmc 1:1 /woa/wifi_bak" || true
    for f in mtk6631w.sys mtk6631w.inf mtk6631w.cat mtk6631w-test.cer onyxwifi.exe; do
      [ -f "$WOA_ROOT/out/mtk6631w_ndis_bak/$f" ] && deploy_file "$WOA_ROOT/out/mtk6631w_ndis_bak/$f" "/woa/wifi_bak/$f"
    done
  fi
  TMP_WBAT=$(mktemp)
  cat <<'EOF' | sed 's/$/\r/' > "$TMP_WBAT"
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
echo.
echo === Status ===
onyxwifi status
echo.
echo === Last Log ===
onyxwifi log
echo.
echo Note: If switching from NDIS 6.30 to WDI for the first time, reboot once (shutdown /r /t 0) so wdiwifi.sys binds cleanly.
EOF
  deploy_file "$TMP_WBAT" "/w.bat"
  cat <<'EOF' | sed 's/$/\r/' > "$TMP_WBAT"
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
  deploy_file "$TMP_WBAT" "/wbak.bat"
  cat <<'EOF' | sed 's/$/\r/' > "$TMP_WBAT"
@echo off
setlocal enabledelayedexpansion
echo === Removing old mtk6631w driver ===
set LAST_OEM=
for /f "tokens=1,* delims=:" %%A in ('pnputil /enum-drivers') do (
  echo(%%B | findstr /i "oem" >nul && set "LAST_OEM=%%B"
  echo(%%B | findstr /i "mtk6631w.inf" >nul && (
    for /f "tokens=1" %%C in ("!LAST_OEM!") do (
      echo Deleting %%C ...
      pnputil /delete-driver %%C /uninstall /force
    )
  )
)
sc delete mtk6631w 2>nul
if exist S:\woa\wifi\mtk6631w-test.cer (
  certutil -addstore Root S:\woa\wifi\mtk6631w-test.cer
  certutil -addstore TrustedPublisher S:\woa\wifi\mtk6631w-test.cer
)
copy /Y S:\woa\wifi\onyxwifi.exe C:\Windows\System32\onyxwifi.exe
if exist S:\woa\fw\WIFI_RAM_CODE_soc1_0_1a_1.bin (
  copy /Y S:\woa\fw\WIFI_RAM_CODE_soc1_0_1a_1.bin C:\Windows\System32\drivers\WIFI_RAM_CODE_soc1_0_1a_1.bin
)
echo.
echo === CLEANED! Tap [KB] -> [RST] to return to U-Boot fastboot ===
EOF
  deploy_file "$TMP_WBAT" "/u.bat"
  printf '@onyxwifi scan\r\n' > "$TMP_WBAT"
  deploy_file "$TMP_WBAT" "/s.bat"
  printf '@onyxwifi status\r\n@echo.\r\n@onyxwifi log\r\n' > "$TMP_WBAT"
  deploy_file "$TMP_WBAT" "/l.bat"
  cat <<'EOF' | sed 's/$/\r/' > "$TMP_WBAT"
@echo off
if not "%1"=="" (
  onyxwifi start %1
  onyxwifi status
  exit /b %errorlevel%
)
onyxwifi start 1 && onyxwifi start 2 && onyxwifi start 3
onyxwifi status
EOF
  deploy_file "$TMP_WBAT" "/g.bat"
  printf '@onyxwifi prevlog\r\n' > "$TMP_WBAT"
  deploy_file "$TMP_WBAT" "/p.bat"
  printf '@shutdown /r /t 0\r\n' > "$TMP_WBAT"
  deploy_file "$TMP_WBAT" "/r.bat"
  rm -f "$TMP_WBAT"
  "$FB" oem run:"fatls mmc 1:1 /woa/wifi"
fi

if [ "$UPDATE_BT" -eq 1 ] && [ -d "$BT_DIR" ]; then
  "$FB" oem run:"fatmkdir mmc 1:1 /woa/bt" || true
  for f in mtk6631b.sys mtk6631b.inf mtk6631b.cat mtk6631b-test.cer onyxbt.exe; do
    [ -f "$BT_DIR/$f" ] && deploy_file "$BT_DIR/$f" "/woa/bt/$f"
  done
  TMP_BBAT=$(mktemp)
  cat <<'EOF' | sed 's/$/\r/' > "$TMP_BBAT"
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
echo.
echo === BT Status ===
onyxbt status
echo.
echo === BT Log ===
onyxbt log
EOF
  deploy_file "$TMP_BBAT" "/b.bat"
  printf '@onyxbt status\r\n@echo.\r\n@onyxbt log\r\n' > "$TMP_BBAT"
  deploy_file "$TMP_BBAT" "/btl.bat"
  rm -f "$TMP_BBAT"
  "$FB" oem run:"fatls mmc 1:1 /woa/bt"
fi

echo "=== Verifying /woa/ on mmc 1:1 ==="
"$FB" oem run:"fatls mmc 1:1 /woa"

if [ "$DO_BOOT" -eq 1 ]; then
  echo "=== Booting Windows 10 ARM64 via run boot_woa ==="
  timeout 6 "$FB" oem run:"run boot_woa" || true
fi
