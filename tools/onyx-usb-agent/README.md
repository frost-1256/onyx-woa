# onyx-usb-agent

Lightweight Win32 ARM64 remote-control agent for Fire HD 8 (2020 / MT8168 / onyx)
over the EL2 virtual USB 2.0 HS CDC-ACM serial bridge (`VID_1209&PID_0003`, bound
automatically by Windows 10 in-box `usbser.sys` with no custom INF required).

## Build (ARM64 MSVC)

From an ARM64 Native Tools Command Prompt for Visual Studio:

```bat
build.bat
```

Zero third-party dependencies (`kernel32.lib`, `advapi32.lib`, `user32.lib`).

## Run on Windows ARM64

```bat
onyx_usb_agent.exe
```

Or specify a port explicitly:

```bat
onyx_usb_agent.exe --port COM3
```

The agent auto-discovers `VID_1209&PID_0003` via the registry and automatically
reconnects across USB cable unplug/replug.

## Host Usage (Linux PC)

The EL2 MTU3 Dual CDC-ACM gadget enumerates on Linux as two `cdc_acm` devices
(`VID:PID 1d6b:0104`):

- `/dev/ttyACM0`: 8-bit transparent binary pipe to `onyx_usb_agent.exe`
- `/dev/ttyACM1`: EL2 hypervisor control console (works even if Windows is hung)

```sh
python3 scripts/onyx-usb-ctl.py ping
python3 scripts/onyx-usb-ctl.py exec "ver & ipconfig"
python3 scripts/onyx-usb-ctl.py push local.sys C:\Windows\System32\drivers\local.sys
python3 scripts/onyx-usb-ctl.py pull C:\Windows\Temp\log.txt ./log.txt
python3 scripts/onyx-usb-ctl.py shell
python3 scripts/onyx-usb-ctl.py reboot
python3 scripts/onyx-usb-ctl.py el2 status
python3 scripts/onyx-usb-ctl.py reboot --el2
```
