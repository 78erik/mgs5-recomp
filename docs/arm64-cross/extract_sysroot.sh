#!/bin/bash
set -euo pipefail
mkdir -p /out
echo '--- sizes in sysroot'
du -sh /sysroot/usr/include /sysroot/usr/lib/aarch64-linux-gnu /sysroot/usr/lib/gcc/aarch64-linux-gnu/13
cd /sysroot
tar -chf - usr/include usr/lib/aarch64-linux-gnu usr/lib/gcc/aarch64-linux-gnu/13 | tar -xf - -C /out
echo '--- sizes extracted'
du -sh /out/usr/include /out/usr/lib/aarch64-linux-gnu /out/usr/lib/gcc/aarch64-linux-gnu/13
