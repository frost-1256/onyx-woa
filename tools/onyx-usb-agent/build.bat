@echo off
REM Build onyx_usb_agent.exe for Windows 10 ARM64 (run from ARM64 Native Tools Command Prompt)
cl /nologo /O2 /W4 /D_UNICODE /DUNICODE onyx_usb_agent.c advapi32.lib user32.lib /Fe:onyx_usb_agent.exe
