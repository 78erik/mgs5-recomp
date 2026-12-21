#!/bin/bash
set -euo pipefail
export PKG_CONFIG_SYSROOT_DIR=/sysroot
export PKG_CONFIG_LIBDIR=/sysroot/usr/lib/aarch64-linux-gnu/pkgconfig:/sysroot/usr/share/pkgconfig
cmake -S /src -B /work/build -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=/tool/aarch64-toolchain.cmake \
  -DCMAKE_BUILD_TYPE=Release \
  -DREXGLUE_GCC_INSTALL_DIR=/sysroot/usr/lib/gcc/aarch64-linux-gnu/13 \
  -DREXGLUE_BUILD_TESTS=OFF -DREXGLUE_ENABLE_TRACY=OFF \
  -DCMAKE_INSTALL_PREFIX=/work/install "$@"
