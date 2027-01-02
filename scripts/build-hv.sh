#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CC="${CC:-/nix/store/ndp71ywqxxlfa053g6858gwqlclcxpv9-clang-21.1.8/bin/clang}"
LD="${LD:-/nix/store/7sqyvzclcjwy7jrflx4v62pbqchb08i0-lld-21.1.8/bin/ld.lld}"
OBJCOPY="${OBJCOPY:-/nix/store/bliwbkqna3r8mb9809pl2ayv09w70is7-llvm-binutils-21.1.8/bin/llvm-objcopy}"

mkdir -p "$ROOT/hv/build" "$ROOT/out"
W64=(--target=aarch64-none-elf -mcpu=cortex-a53 -mstrict-align -ffreestanding -fno-builtin -fno-stack-protector -fno-pic
     -mgeneral-regs-only -mno-outline-atomics -O2 -Wall -Wextra -Werror)

OBJS=()
for f in hv_entry.S hv_fb.c hv_mmu.c hv_smp.c hv_stage2.c hv_vgic.c hv_xhci.c hv_vsdhci.c \
         hv_timer.c hv_cpufreq.c hv_vbus.c hv_ec.c hv_accel.c hv_audio.c hv_connsys.c hv_mali.c hv_osk.c \
         hv_gt9110.c hv_vtouch_xhci.c hv_usb_cdc.c hv_main.c; do
  o="$ROOT/hv/build/${f%.*}.o"
  "$CC" "${W64[@]}" -c "$ROOT/hv/$f" -o "$o"
  OBJS+=("$o")
done
"$LD" -nostdlib -T "$ROOT/hv/hv.ld" -o "$ROOT/hv/build/onyx-woa-hv.elf" "${OBJS[@]}"
"$OBJCOPY" -O binary "$ROOT/hv/build/onyx-woa-hv.elf" "$ROOT/out/onyx-woa-hv.bin"
ls -lh "$ROOT/out/onyx-woa-hv.bin"
