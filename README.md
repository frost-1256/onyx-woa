# onyx-woa — Windows 10 IoT Enterprise LTSC 2021 ARM64 on Amazon Fire HD 8 (2020 / `onyx`)

Native bare-metal bring-up of **unmodified Microsoft Windows 10 IoT Enterprise LTSC 2021 ARM64 (`21H2` / Build `19041.1288`)** on the **Amazon Fire HD 8 (10th Gen / 2020, `KFONWI` / `amazon-onyx`, MediaTek MT8168, 4× Cortex-A53, 2 GiB LPDDR4)** from microSD (`mmc 1`), powered by a custom **AArch64 EL2 thin hypervisor (`onyx-woa-hv`)** with an **always-on-top hardware-overlay On-Screen Keyboard (OSK)** and **AArch64 EDK2 UEFI (`Onyx64Pkg`)**.

> **Disclaimer**: This repository contains **only** our original EL2 hypervisor (`hv/`), AArch64 EDK2 UEFI package (`Onyx64Pkg/`), and offline image/flashing/QEMU tooling (`scripts/`). No copyrighted Microsoft Windows ISOs, WIMs, binaries, or registry hives are included.

## Highlights

- **AArch64 EL2 Thin Hypervisor (`hv/`)**:
  - **Virtual GICv2 (`hv_vgic.c`)** backed by physical MT8168 GICv3 (`EOImode=1`), 4-core SMP via PSCI 1.0 + ARMv8 parking protocol
  - **Virtual SDHCI 3.00 (`hv_vsdhci.c`)** translating MediaTek `MSDC1` (microSD) into a standard ACPI `PNP0D40` SD Host Controller driven by Microsoft's signed in-box **`sdbus.sys` + `sdstor.sys`**
  - **Virtual xHCI 1.0 HID Composite Device (`hv_vtouch_xhci.c` + `hv_gt9110.c`)** exposing Goodix GT9110 capacitive touch (`RID 1`), absolute mouse fallback (`RID 3`, toggle by holding Volume Up 2s), and a **USB HID Keyboard (`RID 4`)** driven by Microsoft's signed in-box **`USBXHCI.SYS` + `USBHUB3.SYS` + `hidusb.sys` + `mouhid.sys` + `kbdhid.sys` + `kbdclass.sys`**
  - **EL2 Always-On-Top Hardware-Overlay OSK (`hv_osk.c`)**:
    - Renders directly into MediaTek **`DISP_OVL0` Layer 3 (`0xB7C38000`, 800×1280 ARGB8888)** alpha-blended in display hardware on top of Windows GOP Layer 0 (`0xB7850000`) — **zero flicker, works above UEFI, Windows Setup, OOBE, WinRE, Login, and Desktop**
    - Compact floating **`[KB]`** toggle button at top-right (gray border during boot → bright cyan border once Windows USB HID is live)
    - Full 5-row keyboard with dedicated **`S+F10`** (`Shift+F10`) macro, `ESC`, `TAB`, sticky `WIN`/`CTL`/`ALT`/`SHF`, `DEL`, arrows, full QWERTY + symbols (`:` `;` `\` `/` `'` `"` `-` `_` `=` `+`), `BS`, `SPC`, `ENT`, and `X` close
    - Intercepts touches on `[KB]` and the open OSK panel inside EL2 before Windows sees them and injects real USB HID Keyboard reports (`RID 4`)
  - **100% eMMC-safe**: Internal eMMC (`mmc 0` / `MSDC0`) is unmapped in EL2 Stage-2 and untouched by `flash-woa-to-sd.sh`
- **AArch64 EDK2 UEFI (`Onyx64Pkg/`)**: Boots unmodified Microsoft ARM64 `bootmgfw.efi` / `winload.efi` with ACPI 5.0 (`MADT`, `GTDT`, `FADT`, `DSDT` with `PNP0D40` + `PNP0D10` xHCI) and GOP (`800×1280` `0xB7850000`)

## Root Causes Solved

| # | Blocker | Root Cause | Fix |
|---|---|---|---|
| 1 | No boot storage | Windows ARM64 has no MediaTek MSDC driver, and `sdbus`/`sdstor` default to Demand-Start (`Start=3`) | EL2 Virtual SDHCI (`hv_vsdhci.c`) + offline `SYSTEM` hive promotion of `sdbus` and `sdstor` to Boot-Start (`Start=0`) |
| 2 | `Sysprep_Online_Specialize_Bcd` (`spbcd.dll`) fails with `0xC0000098` (`STATUS_FILE_INVALID`) / `"Windows Setup could not configure Windows to run on this computer's hardware."` | Offline BCD derived from the Windows ISO `\efi\microsoft\boot\bcd` template lacks `[\Description]` `"System"=dword:1`, `"TreatAsSystem"=dword:1`, and valid `"KeyName"="BCD00000000"`, causing `BcdOpenSystemStore` to reject `\EFI\Microsoft\Boot\BCD` | Explicitly write `KeyName="BCD00000000"`, `System=1`, and `TreatAsSystem=1` in `[\Description]` in `scripts/build-woa-disk.py` |
| 3 | No keyboard during Setup / OOBE / WinRE | USB OTG port is used for fastboot/power and Windows Setup has no built-in touch keyboard for `Shift+F10` | EL2 `DISP_OVL0` Layer 3 Always-On-Top OSK (`hv_osk.c`) + Virtual USB HID Keyboard (`RID_KBD = 4` in `hv_vtouch_xhci.c`) |
| 4 | 2 GiB RAM + microSD tuning | Default pagefile/hibernation/indexing cause heavy thrashing on 2 GiB LPDDR4 + microSD | Offline `SYSTEM`/`SOFTWARE` tuning (`HibernateEnabled=0`, `SysMain`/`WSearch`/`DiagTrack` `Start=4`, fixed pagefile, `EnableFirstLogonAnimation=0`, Touch Keyboard enabled) + `Unattend.xml` OOBE skip & AutoLogon |

## Repository Layout

- `hv/` — AArch64 EL2 thin hypervisor source (`hv_main.c`, `hv_stage2.c`, `hv_vgic.c`, `hv_vsdhci.c`, `hv_vtouch_xhci.c`, `hv_gt9110.c`, **`hv_osk.c`**, `hv_fb.c`, `hv_smp.c`, `hv_timer.c`, `hv_mmu.c`)
- `Onyx64Pkg/` — AArch64 EDK2 UEFI firmware package for Fire HD 8 (`onyx`)
- `scripts/build-hv.sh` — Builds `out/onyx-woa-hv.bin` with `clang` + `ld.lld`
- `scripts/build-woa-disk.py` — Patches NTFS BPB, `SYSTEM`/`SOFTWARE` hives, injects `Unattend.xml`, generates UEFI GPT `BCD` + 260 MiB FAT32 ESP (`out/esp.img`), and assembles a sparse GPT image via Btrfs reflink
- `scripts/flash-woa-to-sd.sh` — Writes the 2-partition GPT (`esp` + `win`) and flashes `esp.simg` + `win.simg` to microSD (`mmc 1`) via U-Boot fastboot
- `scripts/ramboot-woa-sd.sh` — RAM-boots `onyx-woa-hv.bin` + `ONYX64_EFI.fd` + `onyx.dtb` via U-Boot fastboot (`0.5s`, no microSD reflash)
- `scripts/qemu-woa-test.sh` — Local 4-core QEMU (`qemu-system-aarch64`) test harness with virtio-mmio v2 virtual SDHCI backend and Layer 0 + Layer 3 framebuffer capture

## Installation Guide (Using Prebuilt Firmware)

> **Safety**: `flash-woa-to-sd.sh` writes **only** to `mmc 1` (microSD) and `onyx-woa-hv` hides internal eMMC (`MSDC0`) in EL2 Stage-2.

### 1. Prerequisites

- Fire HD 8 (2020 / `onyx`) with **[mainline U-Boot for `onyx`](https://github.com/frost-1256/onyx-linux/tree/mainline-7.4/uboot)** (`2027.01-rc4-onyx`, microSD fastboot + unlocked EL2)
- A **64 GB microSD card** (32 GB minimum)
- Host Linux tools: `python3`, `fastboot`, `wimlib-imagex` (`wimlib` with `libntfs-3g`), `mkfs.ntfs` / `ntfscat` / `ntfscp` / `ntfsls` (`ntfs-3g`), `hivexregedit` (`hivex`), `mkfs.fat` (`dosfstools`), `mmd` / `mcopy` (`mtools`), `img2simg` (`android-tools`), `7z` (or `bsdtar`)
- Your own **Windows 10 IoT Enterprise LTSC 2021 ARM64 ISO** (`en-us_windows_10_iot_enterprise_ltsc_2021_arm64_dvd_*.iso`)

### 2. Download Prebuilt Hypervisor & UEFI

Download `onyx-woa-hv.bin`, `ONYX64_EFI.fd`, and `onyx.dtb` from **[Releases (`v0.1.0`)](https://github.com/frost-1256/onyx-woa/releases/latest)** (or build `onyx-woa-hv.bin` from source with `./scripts/build-hv.sh`).

### 3. Apply `install.wim`, Patch Hives & Build Flash Images

```bash
git clone https://github.com/frost-1256/onyx-woa.git
cd onyx-woa
mkdir -p out/flash

# 1) Extract sources/install.wim and efi/microsoft/boot/bcd from your Windows 10 IoT Enterprise LTSC 2021 ARM64 ISO
7z e -oout /path/to/windows_10_iot_enterprise_ltsc_2021_arm64.iso sources/install.wim efi/microsoft/boot/bcd

# 2) Create 32 GiB sparse NTFS image and apply Index 2 (Windows 10 IoT Enterprise LTSC 2021)
truncate -s 32G out/win.img
mkfs.ntfs -F -f -s 512 -c 4096 -L Windows out/win.img
wimlib-imagex apply out/install.wim 2 out/win.img
rm -f out/install.wim

# 3) Patch NTFS BPB, SYSTEM/SOFTWARE hives, inject Unattend.xml, and build ESP + GPT BCD
python3 scripts/build-woa-disk.py

# 4) Convert esp.img and win.img to Android Sparse Images for U-Boot fastboot
img2simg out/esp.img out/flash/esp.simg 4096
img2simg out/win.img out/flash/win.simg 4096
```

### 4. Flash to microSD & Boot via U-Boot Fastboot

1. Boot the Fire HD 8 into U-Boot fastboot (`18d1:4ee0`).
2. Flash `esp` + `win` onto microSD (`mmc 1`) and boot immediately:
   ```bash
   ./scripts/flash-woa-to-sd.sh --boot
   ```
3. **Subsequent boots (0.5 seconds from U-Boot fastboot)**:
   ```bash
   ./scripts/ramboot-woa-sd.sh
   ```
4. **Using the EL2 On-Screen Keyboard**:
   - Tap **`[KB]`** at the top-right corner once its border turns bright cyan (USB HID active) to open/close the hardware-overlay keyboard on top of any Windows screen.
   - Hold **Volume Up for 2 seconds** to toggle between multi-touch and absolute mouse cursor mode.

## Related Projects

- [`onyx-linux`](https://github.com/frost-1256/onyx-linux) — Mainline Linux 7.4 / postmarketOS & mainline U-Boot for Amazon Fire HD 8 (`onyx`)
- [`onyx-chromeos`](https://github.com/frost-1256/onyx-chromeos) — ChromeOS 150 (`staryu`) with Panfrost, audio & auto-rotation on Amazon Fire HD 8
- [`onyx-w10m`](https://github.com/frost-1256/onyx-w10m) — Windows 10 Mobile ARM32 on Amazon Fire HD 8
- [`onyx-winrt`](https://github.com/frost-1256/onyx-winrt) — Windows RT 8.1 ARM32 on Amazon Fire HD 8
- [`onyx-unixnu`](https://github.com/frost-1256/onyx-unixnu) — iOS 16.7.16 (UniXNU) on Amazon Fire HD 8
