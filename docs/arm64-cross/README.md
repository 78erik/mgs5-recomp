# Cross-compile ReXGlue SDK + MGS5 para Linux ARM64

Procedimento validado em 2026-12-21: Clang 21 **x86-64 nativo** no container, com o rootfs
ARM64 do spike anterior usado como sysroot (`/sysroot`). Evita o QEMU no build.

Validado em 2026-12-21: SDK **961/961 alvos em 531 s** e `mgs5` **592/592 passos em ~34 min**; artefatos em `G:\tools\rexglue-sdk-arm64-cross-out`, `G:\tools\rexglue-mgs5-arm64-out\linux-arm64` e smoke QEMU descrito em `../ARM64_BRINGUP.md`.

Pré-requisitos: Docker Desktop com as imagens `rexglue-arm64-base:latest` (rootfs ARM64 com
Ubuntu 26.04, GCC 13/15, Vulkan 1.4.341, X11/Wayland/GTK/ALSA/Pulse/PipeWire) e `ubuntu:26.04`
amd64. Os arquivos abaixo assumem `/src` (SDK), `/work` (build/install) e `/tool` (esta pasta).

## 1. Imagem de build amd64 com sysroot ARM64

```powershell
docker build --platform linux/amd64 -t rexglue-arm64-cross:latest `
  -f docs/arm64-cross/Dockerfile docs/arm64-cross
```

O `COPY --from=sysroot / /sysroot/` preserva symlinks/permissões (use volume/ext4; não extraia
para NTFS). Requer `python3` no container por causa do `find_host_package(PythonInterp 3)` do
glslang.

## 2. SDK Linux ARM64

```powershell
docker volume create rexglue-arm64-src
docker volume create rexglue-arm64-build
docker run --rm -v G:\tools\rexglue-sdk:/host:ro -v rexglue-arm64-src:/src `
  rexglue-arm64-cross bash -c "cd /host && tar --exclude=./out -cf - . | tar -xf - -C /src"

$env:P=$PWD.Path
docker run --rm -v rexglue-arm64-src:/src -v rexglue-arm64-build:/work `
  -v "$env:P\docs\arm64-cross:/tool:ro" `
  -e PKG_CONFIG_SYSROOT_DIR=/sysroot `
  -e PKG_CONFIG_LIBDIR=/sysroot/usr/lib/aarch64-linux-gnu/pkgconfig:/sysroot/usr/share/pkgconfig `
  rexglue-arm64-cross bash /tool/configure_sdk.sh

docker run --rm -v rexglue-arm64-src:/src -v rexglue-arm64-build:/work `
  -v "$env:P\docs\arm64-cross:/tool:ro" rexglue-arm64-cross `
  bash -c "cmake --build /work/build -j 4 && cmake --build /work/build --target install -j 4"
```

Toolchain: `aarch64-toolchain.cmake` (`CMAKE_SYSTEM_PROCESSOR=aarch64`, `CMAKE_SYSROOT=/sysroot`,
`clang-21 --target=aarch64-linux-gnu`, `CMAKE_ASM_COMPILER_TARGET` para `.S` do FFmpeg/NEON,
`-fuse-ld=lld`, `REXGLUE_GCC_INSTALL_DIR=/sysroot/usr/lib/gcc/aarch64-linux-gnu/13`).
`configure_sdk.sh` passa `--gcc-install-dir` via `REXGLUE_GCC_INSTALL_DIR` e pkg-config com
sysroot.

## 3. Projeto mgs5 (opcional; requer `generated/default` do host)

```powershell
docker volume create rexglue-mgs5-arm64-src
docker volume create rexglue-mgs5-arm64-build
docker run --rm -v G:\pro\recomp\rexglue_mgs5:/host:ro -v rexglue-mgs5-arm64-src:/proj `
  rexglue-arm64-cross bash -c "cd /host && tar --exclude=./out --exclude=./logs --exclude=./cache --exclude=./user -cf - . | tar -xf - -C /proj"

docker run --rm -v rexglue-mgs5-arm64-src:/proj -v rexglue-mgs5-arm64-build:/mgs5build `
  -v rexglue-arm64-build:/work -v "$env:P\docs\arm64-cross:/tool:ro" `
  -e PKG_CONFIG_SYSROOT_DIR=/sysroot `
  -e PKG_CONFIG_LIBDIR=/sysroot/usr/lib/aarch64-linux-gnu/pkgconfig:/sysroot/usr/share/pkgconfig `
  rexglue-arm64-cross bash /tool/configure_mgs5.sh
```

O `mgs5` depende do codegen, cuja ferramenta seria o `rexglue` AArch64 (não executa no container
amd64). Como `generated/default` já foi gerado no host, `skip_codegen.sh` reescreve `codegen.d`
para os caminhos do container e atualiza os timestamps; `run_codegen_stub.sh` troca o `rexglue`
por um stub que sai 0 só para o Ninja registrar as deps do codegen no `.ninja_deps`, restaurando
o binário em seguida. Depois:

```powershell
docker run --rm -v rexglue-mgs5-arm64-src:/proj -v rexglue-mgs5-arm64-build:/mgs5build `
  -v rexglue-arm64-build:/work -v "$env:P\docs\arm64-cross:/tool:ro" `
  -e PKG_CONFIG_SYSROOT_DIR=/sysroot `
  -e PKG_CONFIG_LIBDIR=/sysroot/usr/lib/aarch64-linux-gnu/pkgconfig:/sysroot/usr/share/pkgconfig `
  rexglue-arm64-cross bash /tool/run_codegen_stub.sh`

docker run --rm -v rexglue-mgs5-arm64-src:/proj -v rexglue-mgs5-arm64-build:/mgs5build `
  -v rexglue-arm64-build:/work -v "$env:P\docs\arm64-cross:/tool:ro" `
  -e PKG_CONFIG_SYSROOT_DIR=/sysroot `
  -e PKG_CONFIG_LIBDIR=/sysroot/usr/lib/aarch64-linux-gnu/pkgconfig:/sysroot/usr/share/pkgconfig `
  rexglue-arm64-cross bash -c "cmake --build /mgs5build/build --target mgs5 -j 4"
```

O toolchain do projeto adiciona `/work/install` ao `CMAKE_FIND_ROOT_PATH` e passa
`--gcc-install-dir=/sysroot/usr/lib/gcc/aarch64-linux-gnu/13` (o SDK instalado foi compilado
com libstdc++ 13 e recusa mistura com libstdc++ 15 via `rexglue_check_stdlib`).

## 4. Alternativa mais leve: cross-compile direto no host Windows

O VM Docker local está limitado a 2 GB (`~/.wslconfig`), insuficiente para o PCH gigante do
`mgs5_recompiled` (o engine cai/OOM). Sem container, usando o mesmo sysroot extraído:

1. Extraia apenas o sysroot necessário para `G:\tools\arm64-sysroot` (via container):
   `docker run --rm -v G:\tools\arm64-sysroot:/out -v <repo>\docs\arm64-cross:/tool:ro rexglue-arm64-cross bash /tool/extract_sysroot.sh`
   copie `usr/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1` para `usr/lib/ld-linux-aarch64.so.1`
   e crie um junction NTFS `lib -> usr\lib` (os linker scripts de `libc.so` usam `/lib/...`).
2. Toolchain: `host-aarch64-toolchain.cmake` (Clang 23 x86-64 do host com
   `--target=aarch64-linux-gnu --sysroot=G:/tools/arm64-sysroot
   --gcc-install-dir=G:/tools/arm64-sysroot/usr/lib/gcc/aarch64-linux-gnu/13`, `-fuse-ld=lld`,
   `CMAKE_FIND_ROOT_PATH` com sysroot + SDK ARM64 instalado). As flags precisam estar em
   `CMAKE_C/CXX_FLAGS_INIT` (não só `COMPILER_TARGET`/`CMAKE_SYSROOT`): o
   `rexglue_detect_stdlib` pré-processa usando apenas `${CMAKE_CXX_FLAGS}`; sem isso detecta
   `unknown` e aborta (o SDK foi compilado com libstdc++ 13).
3. Configure com `-DCMAKE_SUPPRESS_REGENERATION=ON` (evita `RERUN_CMAKE` reexecutando o
   toolchain/arquivo importado) e `-DCMAKE_PREFIX_PATH=G:/tools/rexglue-sdk-arm64-cross-out/install`.
4. O codegen aponta para `rexglue` AArch64 (não executa no Windows). Como o `generated/default`
   já está gerado, troque no `build.ninja` apenas o token do comando `... codegen` pelo
   `G:\tools\rexglue-sdk\out\install\win-amd64\bin\rexglue.exe` nativo (ele reporta
   `0 written, 0 unchanged, 1 module up to date` em ~0,1 s). PE sem extensão não executa no
   `cmd.exe`; não basta copiar o `.exe` por cima do ELF.
5. Compile com `ninja -C <build> -j 2 mgs5` (o PCH e os arquivos gerados são grandes; `-j4`
   pode estourar memória mesmo no host).

O binário/objetos saem em `<build>/mgs5` / `CMakeFiles/...`, ELF64 AArch64. Esta via foi usada
para validar a compilação completa do `mgs5` Linux ARM64 sem depender de QEMU.

## 5. Execução

Os artefatos são ELF64 AArch64 (`readelf -h`). Rodar de verdade exige host/VM Linux ARM64 com
Vulkan (ou Android/Switch com backend próprio); `qemu-user` serve apenas para smoke de
loader/execução inicial. O sysroot tem o Vulkan loader, mas não ICD/driver de GPU.
