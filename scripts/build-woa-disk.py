#!/usr/bin/env python3
"""
Build offline Windows 10 IoT Enterprise LTSC 2021 ARM64 disk image for
Amazon Fire HD 8 (2020 / onyx / MT8168) under EL2 Virtual SDHCI + ARM64 UEFI:
  1. Patches NTFS BPB (HiddenSectors/geometry) on out/win.img
  2. Patches SYSTEM & SOFTWARE hives offline (sdbus/sdstor Boot-Start, BasicDisplay, 2GiB RAM tune, Touch Keyboard)
  3. Injects /Windows/Panther/Unattend.xml (skip OOBE, local Admin user 'onyx', AutoLogon, Tokyo timezone)
  4. Builds 260 MiB FAT32 ESP (out/esp.img) with bootmgfw.efi, Fonts, and exact GPT BCD
  5. Assembles sparse 512B-sector GPT disk out/onyx-woa-disk.img for QEMU + fastboot
"""
import os
import shutil
import struct
import subprocess
import sys
import uuid
import zlib

ROOT = "/home/spring/onyx-woa"
OUT = f"{ROOT}/out"
HIVES = f"{OUT}/hives"
WIN_IMG = f"{OUT}/win.img"
ESP_IMG = f"{OUT}/esp.img"
DISK_IMG = f"{OUT}/onyx-woa-disk.img"
ISO_BCD = f"{OUT}/bcd"

# Fixed deterministic GPT GUIDs shared by QEMU disk image, BCD, and U-Boot fastboot flash script!
DISK_GUID = "7a4e91c2-3b60-4d18-9e52-81c4f0a36d21"
ESP_TYPE  = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b"
ESP_GUID  = "2e94c8a1-6d53-4b70-a119-5f3b8c2d4e01"
WIN_TYPE  = "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7"
WIN_GUID  = "8c17f4d2-9a3e-4e85-b640-7d2a1e9f5c02"

SEC = 512
ESP_OFF = 1 * 1024 * 1024          # 1 MiB (LBA 2048)
ESP_SZ  = 260 * 1024 * 1024        # 260 MiB
WIN_OFF = 261 * 1024 * 1024        # 261 MiB (LBA 534528)

def run(cmd, **kw):
    print("+", " ".join(cmd) if isinstance(cmd, list) else cmd, flush=True)
    subprocess.run(cmd, check=True, **kw)

def hex_bytes(b: bytes) -> str:
    return ",".join(f"{x:02x}" for x in b)

def utf16_reg(s: str) -> str:
    return hex_bytes((s + "\0").encode("utf-16le"))

def utf16_multi_reg(items) -> str:
    data = b"".join((s + "\0").encode("utf-16le") for s in items) + b"\x00\x00"
    return hex_bytes(data)

def bcd_gpt_device(disk_guid: str, part_guid: str) -> bytes:
    """88-byte Microsoft BcdDevicePartitionData for a GPT partition."""
    buf = bytearray(88)
    struct.pack_into("<IIII", buf, 16, 6, 0, 0x48, 0)
    buf[32:48] = uuid.UUID(part_guid).bytes_le
    struct.pack_into("<II", buf, 48, 0, 0)  # GPT partition type=0, HardDisk=0
    buf[56:72] = uuid.UUID(disk_guid).bytes_le
    return bytes(buf)

def patch_ntfs_bpb():
    print("=== [1/5] Patching NTFS BPB geometry & HiddenSectors on win.img ===", flush=True)
    sz = os.path.getsize(WIN_IMG)
    hidden_sectors = WIN_OFF // SEC
    with open(WIN_IMG, "r+b") as f:
        for off in (0, sz - 512):
            f.seek(off)
            sec = bytearray(f.read(512))
            if sec[3:11] != b"NTFS    ":
                print(f"  WARN: no NTFS signature at offset {off:#x}, skipping")
                continue
            struct.pack_into("<HHI", sec, 0x18, 63, 255, hidden_sectors)
            f.seek(off)
            f.write(sec)
    print(f"  Set SPT=63, Heads=255, HiddenSectors={hidden_sectors}")

def apply_reg(hive_path: str, reg_body: str):
    reg_file = hive_path + ".patch.reg"
    with open(reg_file, "w", encoding="utf-8", newline="\r\n") as f:
        f.write("Windows Registry Editor Version 5.00\n\n" + reg_body)
    run(["hivexregedit", "--merge", "--prefix", "", hive_path, reg_file])

def patch_windows_hives_and_unattend():
    print("=== [2/5] Patching SYSTEM & SOFTWARE hives + injecting Unattend.xml ===", flush=True)
    os.makedirs(HIVES, exist_ok=True)
    sys_hive = f"{HIVES}/SYSTEM"
    sw_hive = f"{HIVES}/SOFTWARE"

    # Always patch from clean .orig snapshots so re-runs are 100% idempotent
    if not os.path.exists(f"{HIVES}/SYSTEM.orig"):
        with open(f"{HIVES}/SYSTEM.orig", "wb") as out:
            subprocess.run(["ntfscat", WIN_IMG, "/Windows/System32/config/SYSTEM"], stdout=out, check=True)
    if not os.path.exists(f"{HIVES}/SOFTWARE.orig"):
        with open(f"{HIVES}/SOFTWARE.orig", "wb") as out:
            subprocess.run(["ntfscat", WIN_IMG, "/Windows/System32/config/SOFTWARE"], stdout=out, check=True)
    shutil.copy2(f"{HIVES}/SYSTEM.orig", sys_hive)
    shutil.copy2(f"{HIVES}/SOFTWARE.orig", sw_hive)

    # SYSTEM hive:
    # - Promote sdbus + sdstor to Boot-Start (Start=0) so Windows boots off EL2 Virtual SDHCI (PNP0D40)
    # - Ensure BasicDisplay fallback enabled
    # - Disable Hibernation, SysMain, WSearch, DiagTrack for 2 GiB RAM + microSD longevity
    # - Configure 1536 MiB fixed pagefile so 2 GiB RAM never OOMs during specialize/desktop
    sys_reg = f"""
[\\ControlSet001\\Services\\sdbus]
"Start"=dword:00000000

[\\ControlSet001\\Services\\sdstor]
"Start"=dword:00000000

[\\ControlSet001\\Services\\SysMain]
"Start"=dword:00000004

[\\ControlSet001\\Services\\WSearch]
"Start"=dword:00000004

[\\ControlSet001\\Services\\DiagTrack]
"Start"=dword:00000004

[\\ControlSet001\\Control\\Power]
"HibernateEnabled"=dword:00000000
"HibernateEnabledDefault"=dword:00000000

[\\ControlSet001\\Control\\Session Manager\\Power]
"HiberbootEnabled"=dword:00000000

[\\ControlSet001\\Control\\Session Manager\\Memory Management]
"PagingFiles"=hex(7):{utf16_multi_reg(["C:\\pagefile.sys 1536 1536"])}

[\\ControlSet001\\Control\\GraphicsDrivers\\BasicDisplay]
"DisableBasicDisplayFallback"=dword:00000000
"""
    apply_reg(sys_hive, sys_reg)

    # SOFTWARE hive:
    # - Disable slow First Logon Animation on WARP BasicDisplay
    # - Enable Touch Keyboard taskbar icon + auto-invoke on tap
    sw_reg = """
[\\Microsoft\\Windows\\CurrentVersion\\Policies\\System]
"EnableFirstLogonAnimation"=dword:00000000

[\\Microsoft\\TabletTip\\1.7]
"EnableDesktopModeAutoInvoke"=dword:00000001
"TipbandDesiredVisibility"=dword:00000001
"""
    apply_reg(sw_hive, sw_reg)

    # Unattend.xml: skip OOBE cleanly, create local Admin user 'onyx' (blank password), AutoLogon!
    unattend_xml = """<?xml version="1.0" encoding="utf-8"?>
<unattend xmlns="urn:schemas-microsoft-com:unattend">
  <settings pass="specialize">
    <component name="Microsoft-Windows-Shell-Setup" processorArchitecture="arm64" publicKeyToken="31bf3856ad364e35" language="neutral" versionScope="nonSxS" xmlns:wcm="http://schemas.microsoft.com/WMIConfig/2002/State">
      <ComputerName>ONYX-WIN10</ComputerName>
      <TimeZone>Tokyo Standard Time</TimeZone>
    </component>
    <component name="Microsoft-Windows-International-Core" processorArchitecture="arm64" publicKeyToken="31bf3856ad364e35" language="neutral" versionScope="nonSxS">
      <InputLocale>0409:00000409</InputLocale>
      <SystemLocale>en-US</SystemLocale>
      <UILanguage>en-US</UILanguage>
      <UserLocale>en-US</UserLocale>
    </component>
  </settings>
  <settings pass="oobeSystem">
    <component name="Microsoft-Windows-International-Core" processorArchitecture="arm64" publicKeyToken="31bf3856ad364e35" language="neutral" versionScope="nonSxS">
      <InputLocale>0409:00000409</InputLocale>
      <SystemLocale>en-US</SystemLocale>
      <UILanguage>en-US</UILanguage>
      <UserLocale>en-US</UserLocale>
    </component>
    <component name="Microsoft-Windows-Shell-Setup" processorArchitecture="arm64" publicKeyToken="31bf3856ad364e35" language="neutral" versionScope="nonSxS" xmlns:wcm="http://schemas.microsoft.com/WMIConfig/2002/State">
      <OOBE>
        <HideEULAPage>true</HideEULAPage>
        <HideLocalAccountScreen>true</HideLocalAccountScreen>
        <HideOEMRegistrationScreen>true</HideOEMRegistrationScreen>
        <HideOnlineAccountScreens>true</HideOnlineAccountScreens>
        <HideWirelessSetupInOOBE>true</HideWirelessSetupInOOBE>
        <ProtectYourPC>3</ProtectYourPC>
        <SkipMachineOOBE>true</SkipMachineOOBE>
        <SkipUserOOBE>true</SkipUserOOBE>
      </OOBE>
      <UserAccounts>
        <LocalAccounts>
          <LocalAccount wcm:action="add">
            <Name>onyx</Name>
            <DisplayName>onyx</DisplayName>
            <Group>Administrators</Group>
            <Password>
              <Value></Value>
              <PlainText>true</PlainText>
            </Password>
          </LocalAccount>
        </LocalAccounts>
      </UserAccounts>
      <AutoLogon>
        <Enabled>true</Enabled>
        <Username>onyx</Username>
        <Password>
          <Value></Value>
          <PlainText>true</PlainText>
        </Password>
      </AutoLogon>
    </component>
  </settings>
</unattend>
"""
    unattend_path = f"{OUT}/Unattend.xml"
    with open(unattend_path, "w", encoding="utf-8", newline="\r\n") as f:
        f.write(unattend_xml)

    # Write patched hives and Unattend.xml into win.img
    run(["ntfscp", "-f", WIN_IMG, sys_hive, "/Windows/System32/config/SYSTEM"])
    run(["ntfscp", "-f", WIN_IMG, sw_hive, "/Windows/System32/config/SOFTWARE"])
    run(["ntfscp", "-f", WIN_IMG, unattend_path, "/Windows/System32/Sysprep/Unattend.xml"])
    run(["ntfscp", "-f", WIN_IMG, unattend_path, "/Unattend.xml"])

def build_esp():
    print("=== [3/5] Building 260 MiB FAT32 ESP with UEFI bootloader & GPT BCD ===", flush=True)
    efi_stage = f"{OUT}/efi-stage"
    if os.path.exists(efi_stage):
        shutil.rmtree(efi_stage)
    os.makedirs(f"{efi_stage}/en-US", exist_ok=True)
    os.makedirs(f"{efi_stage}/Fonts", exist_ok=True)

    # Extract version-matched EFI boot files directly from win.img
    for src, dst in [
        ("/Windows/Boot/EFI/bootmgfw.efi", f"{efi_stage}/bootmgfw.efi"),
        ("/Windows/Boot/EFI/boot.stl", f"{efi_stage}/boot.stl"),
        ("/Windows/Boot/EFI/en-US/bootmgfw.efi.mui", f"{efi_stage}/en-US/bootmgfw.efi.mui"),
    ]:
        with open(dst, "wb") as out:
            subprocess.run(["ntfscat", WIN_IMG, src], stdout=out, check=True)

    # Extract boot fonts
    fonts = subprocess.run(["ntfsls", "-f", WIN_IMG, "-p", "/Windows/Boot/Fonts"],
                           capture_output=True, text=True, check=True).stdout.splitlines()
    for fn in fonts:
        fn = fn.strip()
        if not fn or fn in (".", "..") or not fn.lower().endswith(".ttf"):
            continue
        with open(f"{efi_stage}/Fonts/{fn}", "wb") as out:
            subprocess.run(["ntfscat", WIN_IMG, f"/Windows/Boot/Fonts/{fn}"], stdout=out, check=True)

    # Build pristine UEFI GPT BCD from the ISO BCD template
    bcd_path = f"{efi_stage}/BCD"
    shutil.copy2(ISO_BCD, bcd_path)

    esp_dev = hex_bytes(bcd_gpt_device(DISK_GUID, ESP_GUID))
    win_dev = hex_bytes(bcd_gpt_device(DISK_GUID, WIN_GUID))

    bcd_reg = f"""
[\\Description]
"KeyName"=hex(1):{utf16_reg("BCD00000000")}
"System"=dword:00000001
"TreatAsSystem"=dword:00000001

[-\\Objects\\{{7619dcc8-fafe-11d9-b411-000476eba25f}}]
[-\\Objects\\{{7619dcc9-fafe-11d9-b411-000476eba25f}}\\Elements\\26000010]
[-\\Objects\\{{7619dcc9-fafe-11d9-b411-000476eba25f}}\\Elements\\26000022]

[\\Objects\\{{9dea862c-5cdd-4e70-acc1-f32b344d4795}}\\Elements\\11000001]
"Element"=hex(3):{esp_dev}

[\\Objects\\{{9dea862c-5cdd-4e70-acc1-f32b344d4795}}\\Elements\\12000002]
"Element"=hex(1):{utf16_reg("\\EFI\\Microsoft\\Boot\\bootmgfw.efi")}

[\\Objects\\{{9dea862c-5cdd-4e70-acc1-f32b344d4795}}\\Elements\\25000004]
"Element"=hex(3):00,00,00,00,00,00,00,00

[\\Objects\\{{7619dcc9-fafe-11d9-b411-000476eba25f}}\\Elements\\11000001]
"Element"=hex(3):{win_dev}

[\\Objects\\{{7619dcc9-fafe-11d9-b411-000476eba25f}}\\Elements\\12000002]
"Element"=hex(1):{utf16_reg("\\Windows\\system32\\winload.efi")}

[\\Objects\\{{7619dcc9-fafe-11d9-b411-000476eba25f}}\\Elements\\12000004]
"Element"=hex(1):{utf16_reg("Windows 10 IoT Enterprise LTSC 2021")}

[\\Objects\\{{7619dcc9-fafe-11d9-b411-000476eba25f}}\\Elements\\21000001]
"Element"=hex(3):{win_dev}

[\\Objects\\{{7619dcc9-fafe-11d9-b411-000476eba25f}}\\Elements\\22000002]
"Element"=hex(1):{utf16_reg("\\Windows")}

[\\Objects\\{{7619dcc9-fafe-11d9-b411-000476eba25f}}\\Elements\\16000049]
"Element"=hex(3):01

[\\Objects\\{{7619dcc9-fafe-11d9-b411-000476eba25f}}\\Elements\\25000020]
"Element"=hex(3):00,00,00,00,00,00,00,00

[\\Objects\\{{7619dcc9-fafe-11d9-b411-000476eba25f}}\\Elements\\250000e0]
"Element"=hex(3):01,00,00,00,00,00,00,00

[\\Objects\\{{7619dcc9-fafe-11d9-b411-000476eba25f}}\\Elements\\26000090]
"Element"=hex(3):01

[\\Objects\\{{7619dcc9-fafe-11d9-b411-000476eba25f}}\\Elements\\260000b0]
"Element"=hex(3):01
"""
    apply_reg(bcd_path, bcd_reg)

    # Create FAT32 ESP image
    if os.path.exists(ESP_IMG):
        os.unlink(ESP_IMG)
    with open(ESP_IMG, "wb") as f:
        f.truncate(ESP_SZ)
    run(["mkfs.fat", "-F", "32", "-S", "512", "-n", "SYSTEM", ESP_IMG])
    run(["mmd", "-i", ESP_IMG, "::/EFI", "::/EFI/Boot", "::/EFI/Microsoft", "::/EFI/Microsoft/Boot",
         "::/EFI/Microsoft/Boot/en-US", "::/EFI/Microsoft/Boot/Fonts"])
    run(["mcopy", "-o", "-i", ESP_IMG, f"{efi_stage}/bootmgfw.efi", "::/EFI/Boot/bootaa64.efi"])
    run(["mcopy", "-o", "-i", ESP_IMG, f"{efi_stage}/bootmgfw.efi", "::/EFI/Microsoft/Boot/bootmgfw.efi"])
    run(["mcopy", "-o", "-i", ESP_IMG, f"{efi_stage}/boot.stl", "::/EFI/Microsoft/Boot/boot.stl"])
    run(["mcopy", "-o", "-i", ESP_IMG, bcd_path, "::/EFI/Microsoft/Boot/BCD"])
    run(["mcopy", "-o", "-i", ESP_IMG, f"{efi_stage}/en-US/bootmgfw.efi.mui", "::/EFI/Microsoft/Boot/en-US/bootmgfw.efi.mui"])
    for fn in sorted(os.listdir(f"{efi_stage}/Fonts")):
        run(["mcopy", "-o", "-i", ESP_IMG, f"{efi_stage}/Fonts/{fn}", f"::/EFI/Microsoft/Boot/Fonts/{fn}"])

def build_gpt_disk():
    print("=== [4/5] Assembling sparse 512B GPT disk image ===", flush=True)
    win_sz = os.path.getsize(WIN_IMG)
    total_sz = WIN_OFF + win_sz + 1 * 1024 * 1024
    total_lba = total_sz // SEC

    if os.path.exists(DISK_IMG):
        os.unlink(DISK_IMG)
    with open(DISK_IMG, "wb") as out:
        out.truncate(total_sz)
        # Copy ESP
        with open(ESP_IMG, "rb") as ef:
            out.seek(ESP_OFF)
            shutil.copyfileobj(ef, out, 4 * 1024 * 1024)
        # Copy WIN_IMG into WIN_OFF: try instant Btrfs FICLONERANGE reflink first, else SEEK_DATA
        import fcntl
        FICLONERANGE = 0x4020940D
        cloned = False
        try:
            with open(WIN_IMG, "rb") as wf:
                out.flush()
                # Clone in 1 GiB chunks (4K-aligned)
                chunk = 1024 * 1024 * 1024
                for off in range(0, win_sz, chunk):
                    ln = min(chunk, win_sz - off)
                    args = struct.pack("<qQQQ", wf.fileno(), off, ln, WIN_OFF + off)
                    fcntl.ioctl(out.fileno(), FICLONERANGE, args)
                cloned = True
                print(f"  Cloned {win_sz/(1024**3):.1f} GiB win.img via instant Btrfs reflink!", flush=True)
        except OSError as e:
            print(f"  Reflink unavailable ({e}), falling back to sparse SEEK_DATA copy...", flush=True)

        if not cloned:
            with open(WIN_IMG, "rb") as wf:
                fd = wf.fileno()
                cur = 0
                copied = 0
                while cur < win_sz:
                    try:
                        ds = os.lseek(fd, cur, os.SEEK_DATA)
                    except OSError:
                        break
                    if ds >= win_sz:
                        break
                    try:
                        hs = os.lseek(fd, ds, os.SEEK_HOLE)
                    except OSError:
                        hs = win_sz
                    hs = min(hs, win_sz)
                    p = ds
                    while p < hs:
                        n = min(4 * 1024 * 1024, hs - p)
                        os.lseek(fd, p, os.SEEK_SET)
                        buf = os.read(fd, n)
                        out.seek(WIN_OFF + p)
                        out.write(buf)
                        copied += n
                        p += n
                    cur = hs
                print(f"  Copied {copied/(1024**2):.1f} MiB of populated NTFS blocks.", flush=True)

        # Protective MBR
        mbr = bytearray(512)
        mbr[446:462] = struct.pack("<BBBBBBBBII", 0x00, 0x00, 0x02, 0x00, 0xEE, 0xFF, 0xFF, 0xFF,
                                   1, min(total_lba - 1, 0xFFFFFFFF))
        mbr[510:512] = b"\x55\xAA"
        out.seek(0)
        out.write(mbr)

        # GPT entries
        ents = bytearray(128 * 128)
        def put_ent(idx, tguid, uguid, flba, llba, name):
            e = bytearray(128)
            e[0:16] = uuid.UUID(tguid).bytes_le
            e[16:32] = uuid.UUID(uguid).bytes_le
            struct.pack_into("<QQQ", e, 32, flba, llba, 0)
            enc = name.encode("utf-16le")
            e[56:56 + len(enc)] = enc
            ents[idx * 128:(idx + 1) * 128] = e

        put_ent(0, ESP_TYPE, ESP_GUID, ESP_OFF // SEC, (ESP_OFF + ESP_SZ) // SEC - 1, "esp")
        put_ent(1, WIN_TYPE, WIN_GUID, WIN_OFF // SEC, (WIN_OFF + win_sz) // SEC - 1, "win")

        ents_crc = zlib.crc32(ents) & 0xFFFFFFFF
        disk_guid_b = uuid.UUID(DISK_GUID).bytes_le
        first_usable = 34
        last_usable = total_lba - 34

        def make_hdr(cur_lba, bak_lba, ent_lba):
            h = bytearray(512)
            struct.pack_into("<8sIIIIQQQQ16sQIII", h, 0,
                             b"EFI PART", 0x00010000, 92, 0, 0,
                             cur_lba, bak_lba, first_usable, last_usable,
                             disk_guid_b, ent_lba, 128, 128, ents_crc)
            crc = zlib.crc32(h[:92]) & 0xFFFFFFFF
            struct.pack_into("<I", h, 16, crc)
            return h

        out.seek(1 * SEC)
        out.write(make_hdr(1, total_lba - 1, 2))
        out.seek(2 * SEC)
        out.write(ents)
        out.seek((total_lba - 33) * SEC)
        out.write(ents)
        out.seek((total_lba - 1) * SEC)
        out.write(make_hdr(total_lba - 1, 1, total_lba - 33))

    print(f"=== [5/5] DONE! Sparse GPT disk ready: {DISK_IMG} ===", flush=True)

if __name__ == "__main__":
    patch_ntfs_bpb()
    patch_windows_hives_and_unattend()
    build_esp()
    build_gpt_disk()
