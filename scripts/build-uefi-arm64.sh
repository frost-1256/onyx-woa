#!/usr/bin/env bash
set -euo pipefail

ROOT=/home/spring/onyx-woa
EDK2="$ROOT/edk2"

nix-shell -p clang lld llvm acpica-tools python3 gnumake gcc util-linux --run "
set -euo pipefail
export WORKSPACE='$EDK2'
export PACKAGES_PATH='$EDK2:$ROOT'
export EDK_TOOLS_PATH='$EDK2/BaseTools'
export PYTHON_COMMAND=python3

# Create clean clang toolchain symlinks for CLANGDWARF
TBIN='$ROOT/out/clang-bin'
mkdir -p \"\$TBIN\"
for tool in clang ld.lld llvm-ar llvm-objcopy llvm-as; do
  ln -sf \"\$(command -v \"\$tool\")\" \"\$TBIN/\$tool\"
done
export CLANGDWARF_BIN=\"\$TBIN/\"

if [ ! -x '$EDK2/BaseTools/Source/C/bin/LzmaCompress' ]; then
  sed -i 's/-Werror//g' '$EDK2/BaseTools/Source/C/Makefiles/header.makefile'
  make -C '$EDK2/BaseTools' -j\"\$(nproc)\"
fi

cd '$EDK2'
set +u
source edksetup.sh BaseTools
set -u

build -a AARCH64 -t CLANGDWARF -b DEBUG -p Onyx64Pkg/Onyx64Pkg.dsc -n \"\$(nproc)\"
mkdir -p '$ROOT/out'
cp -f '$EDK2/Build/Onyx64Pkg/DEBUG_CLANGDWARF/FV/ONYX64_EFI.fd' '$ROOT/out/ONYX64_EFI.fd'
ls -lh '$ROOT/out/ONYX64_EFI.fd'
"
