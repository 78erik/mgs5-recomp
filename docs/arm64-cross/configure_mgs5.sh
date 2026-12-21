#!/bin/bash
set -euo pipefail
export PKG_CONFIG_SYSROOT_DIR=/sysroot
export PKG_CONFIG_LIBDIR=/sysroot/usr/lib/aarch64-linux-gnu/pkgconfig:/sysroot/usr/share/pkgconfig
bash /tool/skip_codegen.sh
cmake -S /proj -B /mgs5build/build -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/tool/mgs5-aarch64-toolchain.cmake \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/work/install "$@"
