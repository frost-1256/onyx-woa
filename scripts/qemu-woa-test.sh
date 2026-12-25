#!/usr/bin/env bash
# Boot Windows 10 IoT Enterprise LTSC 2021 ARM64 in QEMU "virt" under onyx-10x-hv + ONYX64_EFI.fd!
set -euo pipefail

WOA=/home/spring/onyx-woa
HV_SRC=/home/spring/onyx-woa
FD_SRC=/home/spring/onyx-win10x
WORK=${WORK:-/tmp/woa-qemu}
SECS=${1:-180}
SNAPSHOT=${SNAPSHOT:-on}
QEMU=${QEMU:-/nix/store/9ihv5zpj6l7fl12mdcxrbmiih3wgrmhw-qemu-11.1.1/bin/qemu-system-aarch64}
CC=/nix/store/ndp71ywqxxlfa053g6858gwqlclcxpv9-clang-21.1.8/bin/clang
LD=/nix/store/7sqyvzclcjwy7jrflx4v62pbqchb08i0-lld-21.1.8/bin/ld.lld
OBJCOPY=/nix/store/bliwbkqna3r8mb9809pl2ayv09w70is7-llvm-binutils-21.1.8/bin/llvm-objcopy
FD="$FD_SRC/out/ONYX64_EFI.fd"
DISK="${DISK:-$WOA/out/onyx-woa-disk.img}"

mkdir -p "$WORK"
rm -rf "$WORK/hv" "$WORK"/*.o "$WORK/uart.log" "$WORK/mon" "$WORK"/fb.*
mkdir "$WORK/hv"
cp "$HV_SRC"/hv/*.[chS] "$HV_SRC"/hv/*.ld "$WORK/hv/"

python3 - "$WORK/hv/hv_vsdhci.c" <<'PY'
import sys
src = open("/home/spring/onyx-w10m/scripts/qemu-w10m-test.sh").read()
a = src.index("cat > \"$WORK/hv/hv_vsdhci.c\" <<'EOF'\n") + len("cat > \"$WORK/hv/hv_vsdhci.c\" <<'EOF'\n")
b = src.index("\nEOF\n", a)
open(sys.argv[1], "w").write(src[a:b] + "\n")
PY

python3 - "$WORK/hv/" <<'PY'
import sys
h = sys.argv[1]
def sub(f, a, b):
    s = open(h + f).read(); assert a in s, (f, a); open(h + f, 'w').write(s.replace(a, b, 1))
sub('hv_fb.c', 'i < 100000U; ++i) {', 'i < 1U; ++i) {')
sub('hv_main.c', 'hv_stage2_init();', 'hv_stage2_init(); extern void hv_qemu_sd_preinit(void); hv_qemu_sd_preinit();')
sub('hv_vtouch_xhci.c', 'hv_gt9110_start();', 'hv_puts(COL_GREEN, "[vTouch] CONFIGURED (HID Touch active!)\\r\\n"); hv_gt9110_start();')
PY

W64=(--target=aarch64-none-elf -mcpu=cortex-a53 -mstrict-align -ffreestanding -fno-builtin -fno-stack-protector -fno-pic
     -mgeneral-regs-only -mno-outline-atomics -O2 -Wall -Wextra -Werror
     -DHV_QEMU_TEST=1
     -DHV_UART0_BASE=0x09000000ULL -DHV_GICD_BASE=0x08000000ULL -DHV_GICR_BASE=0x080A0000ULL -DHV_GICR_SIZE=0x00F60000ULL)

cd "$WORK"
O=()
for f in hv_entry.S hv_fb.c hv_mmu.c hv_smp.c hv_stage2.c hv_vgic.c hv_xhci.c hv_vsdhci.c \
         hv_timer.c hv_osk.c hv_gt9110.c hv_vtouch_xhci.c hv_main.c; do
  "$CC" "${W64[@]}" -c "hv/$f" -o "${f%.*}.o"; O+=("${f%.*}.o")
done
"$LD" -nostdlib -T hv/hv.ld -o hv.elf "${O[@]}"
"$OBJCOPY" -O binary hv.elf hv.bin

echo "=== Launching QEMU with Windows 10 IoT Enterprise LTSC 2021 ARM64 ($DISK, snapshot=$SNAPSHOT) for ${SECS}s ==="
"$QEMU" -M virt,virtualization=on,gic-version=3 -cpu cortex-a53,cntfrq=13000000 -smp 4 -m 2048 -display none \
  -no-shutdown -no-reboot \
  -global virtio-mmio.force-legacy=false \
  -serial file:uart.log -monitor unix:mon,server,nowait \
  -drive if=none,id=sd0,file="$DISK",format=raw,snapshot="$SNAPSHOT" \
  -device virtio-blk-device,drive=sd0 \
  -device loader,file="$FD",addr=0x41200000,force-raw=on \
  -device loader,file=hv.bin,addr=0x41000000,force-raw=on -device loader,addr=0x41000000,cpu-num=0 2>qemu.log &
Q=$!; trap 'kill $Q 2>/dev/null || true' EXIT

for ((i = 0; i < SECS * 2; i++)); do
  sleep 0.5
  kill -0 $Q 2>/dev/null || break
  grep -qaE 'UNHANDLED|FATAL|ASSERT|ResetType' uart.log 2>/dev/null && { sleep 0.5; break; }
done

python3 - <<'PY'
import re, socket, time
s = socket.socket(socket.AF_UNIX); s.connect('mon'); s.settimeout(5)
def cmd(c):
    if c: s.sendall((c + '\n').encode())
    b = b''
    while not b.endswith(b'(qemu) '): b += s.recv(65536)
    return b.decode(errors='replace')
cmd(''); cmd('pmemsave 0xB7850000 4096000 fb.raw'); cmd('pmemsave 0xB7C38000 4096000 ovl3.raw'); time.sleep(0.3)
r = open('fb.raw', 'rb').read()
ov = open('ovl3.raw', 'rb').read()
o = bytearray(800 * 1280 * 3)
for i in range(0, 800 * 1280 * 4, 4):
    j = (i >> 2) * 3
    if ov[i + 3]:
        o[j], o[j + 1], o[j + 2] = ov[i + 2], ov[i + 1], ov[i]
    else:
        o[j], o[j + 1], o[j + 2] = r[i + 2], r[i + 1], r[i]
open('fb.ppm', 'wb').write(b'P6 800 1280 255\n' + bytes(o))
for l in cmd('info registers -a').splitlines():
    if re.match(r'CPU#| ?PC=|PSTATE=', l): print(l.strip())
PY

echo "=== UART tail ==="
tail -n 35 uart.log || true
