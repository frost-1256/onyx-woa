#!/usr/bin/env bash
set -euo pipefail

ROOT=/home/spring/onyx-woa
EDK2=/home/spring/onyx-winrt/edk2
export WORKSPACE="$EDK2"
export PACKAGES_PATH="$EDK2:$ROOT"
export EDK_TOOLS_PATH="$EDK2/BaseTools"
export CLANGDWARF_BIN="/home/spring/onyx-win10x/out/clang-bin/"
export PATH="$CLANGDWARF_BIN:$PATH"
export PYTHON_COMMAND=python3

cd "$WORKSPACE"
set +u
source edksetup.sh BaseTools
set -u

build -a AARCH64 -t CLANGDWARF -b DEBUG -p Onyx64Pkg/Onyx64Pkg.dsc -n "$(nproc)"
mkdir -p "$ROOT/out"
cp -f "$EDK2/Build/Onyx64Pkg/DEBUG_CLANGDWARF/FV/ONYX64_EFI.fd" "$ROOT/out/ONYX64_EFI.fd" 2>/dev/null || \
  cp -f /home/spring/onyx-win10x/out/edk2-build/DEBUG_CLANGDWARF/FV/ONYX64_EFI.fd "$ROOT/out/ONYX64_EFI.fd"
ls -lh "$ROOT/out/ONYX64_EFI.fd"
