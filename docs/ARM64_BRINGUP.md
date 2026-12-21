# ARM64 / Switch Bring-up Notes (Fase 3)

Estado em 2026-12-21. O objetivo desta fase é sair do host Windows x86-64 e validar
compilação/execução ARM64 (Linux/Android primeiro, Switch depois).

## Linux ARM64 — spike em container QEMU (resultado parcial positivo)

Ambiente: Docker Desktop com `--platform linux/arm64` (QEMU user-mode), imagem
`ubuntu:26.04` arm64, `clang-21`/`lld-21` (21.1.8), CMake 4.2, Ninja 1.13,
`libvulkan-dev` 1.4.341, `libvulkan-memory-allocator-dev`, `g++-13` e
`libstdc++-13-dev`, além das libs de desenvolvimento X11/Wayland/GTK/ALSA/Pulse/PipeWire.
O SDK local (com os patches `runtime-fixes` + `codegen-fix`) foi montado em `/src` somente
leitura, com `/src/out` sobrescrito por um volume gravável (o build escreve em
`/src/out/linux-arm64`). OCMake foi gerado em `/work/build`.

Configuração usada (equivalente ao preset `linux-arm64` com GCC 13):

```bash
cmake -S /src -B /work/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=clang-21 -DCMAKE_CXX_COMPILER=clang++-21 \
  -DCMAKE_C_FLAGS='--gcc-install-dir=/usr/lib/gcc/aarch64-linux-gnu/13' \
  -DCMAKE_CXX_FLAGS='--gcc-install-dir=/usr/lib/gcc/aarch64-linux-gnu/13' \
  -DREXGLUE_GCC_INSTALL_DIR=/usr/lib/gcc/aarch64-linux-gnu/13 \
  -DREXGLUE_BUILD_TESTS=OFF -DREXGLUE_ENABLE_TRACY=OFF \
  -DCMAKE_INSTALL_PREFIX=/work/install
```

Resultado do configure (606 s sob QEMU):

- `Platform: linux-arm64`, compilador Clang 21.1.8, C++23;
- `GPU: D3D12=OFF Vulkan=ON`, `Perf Counters: ON`, `Tracy: OFF`;
- flags ARM64 aplicadas: `-march=armv8-a` (sem modelo large/lld obrigatório);
- offset físico decidido em configure (`REX_PHYSICAL_OFFSET_IN_CODE`).

Build (`ninja -C /work/build rexbase rexcodegen -j4`): **parcial**, interrompido por
inviabilidade de tempo sob QEMU (>70 min no total e engine Docker sobrecarregado). Artefatos
já produzidos em `G:\tools\rexglue-sdk-arm64-out\linux-arm64`:

- `librexbase.so` (2.585.488 B), `librexppc.so` (167.728 B), `librexkernel.so` (3.164.176 B),
  `librexapp.so` (261.424 B) — todos **ELF64 AArch64** (`e_machine = 0xB7`);
- estáticas de apoio: `libexcrypt.a`, `liblibavcodec.a`, `liblibavutil.a`, `libspdlog.a`,
  `libtlsf.a`, `libxxhash.a`, `libdisasm.a`.

Conclusão do spike: os caminhos ARM64 do núcleo do SDK (`base`, `ppc`, `kernel`, `app`)
**configuram e compilam** para Linux AArch64 com Clang 21/GCC 13. QEMU user-mode não é
adequado para o build completo nem para medir FPS; é preciso host/CI ARM64 nativo ou
cross-compile com sysroot. O container foi encerrado com `wsl --shutdown` para liberar a CPU
(o Docker Desktop pode exigir restart).

## Linux ARM64 — cross-compile nativo x86-64 → AArch64 (2026-12-21)

Para eliminar o custo do QEMU, o SDK foi cross-compilado com Clang 21 x86-64 rodando
nativamente em container amd64, usando o rootfs ARM64 do spike anterior como sysroot; o
projeto mgs5 foi então cross-compilado no próprio host Windows com Clang 23 (após o container
de 2 GB estourar no PCH). Scripts reproduzíveis em `docs/arm64-cross/` (Dockerfile, toolchains,
configure e skip de codegen).

- **Imagem `rexglue-arm64-cross:latest` (amd64, 2.75 GB):** build multi-stage
  (`rexglue-arm64-base` arm64 copiado para `/sysroot` + `ubuntu:26.04` amd64 com
  `clang-21`, `lld-21`, `cmake`, `ninja-build`, `pkg-config`, `binutils`, `file` e
  `python3`, exigido pelo `find_host_package(PythonInterp 3)` do glslang).
- **Toolchain:** `CMAKE_SYSTEM_NAME=Linux`, `CMAKE_SYSTEM_PROCESSOR=aarch64`,
  `CMAKE_SYSROOT=/sysroot`, `clang-21 --target=aarch64-linux-gnu` com
  `CMAKE_ASM_COMPILER_TARGET` (os `.S` NEON do FFmpeg não herdam o target C),
  `-fuse-ld=lld`, `REXGLUE_GCC_INSTALL_DIR=/sysroot/usr/lib/gcc/aarch64-linux-gnu/13`
  (`--gcc-install-dir`), `PKG_CONFIG_SYSROOT_DIR=/sysroot` e `PKG_CONFIG_LIBDIR` do
  multiarch. `find_package(Vulkan 1.4.313)` encontrou 1.4.341 no sysroot; X11-xcb,
  Wayland e Iconv ok.
- **SDK Linux ARM64 (completo):** `Platform: linux-arm64`, Clang 21.1.8, C++23,
  `GPU: D3D12=OFF Vulkan=ON`, `Tracy=OFF`, `Perf Counters=ON`; build Release
  **961/961 alvos em 531 s** (contra >70 min parciais sob QEMU) e install de **38 MB**
  em `/work/install`. Todos os artefatos verificados com `readelf -h` (`ELF64`,
  `Machine: AArch64`): `rexglue` (3,3 MB) e 16 `librex*.so` — base, ppc, kernel, app,
  gpu, gpu-xenos-null/vulkan, apu(-sdl3), hid(-sdl3), ui(-sdl3), filesystem, xam, xbdm —
  além de `libSDL3.so.0.4.14`. Cópias no host em
  `G:\tools\rexglue-sdk-arm64-cross-out\linux-arm64` e `...\install`.
- **Projeto `mgs5`:** Linux ARM64 cross-compilado no host Windows (Clang 23.1.5 `--target=aarch64-linux-gnu --sysroot=G:/tools/arm64-sysroot`, `-fuse-ld=lld`): configure ok, codegen executado pelo `rexglue.exe` nativo (0 written/1176 unchanged/1 module up-to-date em 0,1 s; o ELF AArch64 não executa no Windows), build **592/592 passos** com `-j2` em ~34 min (log 19:15:51–19:50:07; PCH ~93 s) e exit 0. Resultado: `mgs5` **ELF64 AArch64 PIE** de 134.947.384 B (interpreter `/lib/ld-linux-aarch64.so.1`; NEEDED `librexxam.so`, `librexxbdm.so`, `librexapp.so`, `librexkernel.so`, `librexppc.so`, `librexbase.so`, `libstdc++.so.6`, `libm.so.6`, `libgcc_s.so.1`, `libc.so.6`) + 17 libs runtime copiadas ao lado (16 `librex*.so` + `libSDL3.so.0`), em `G:\tools\rexglue-mgs5-arm64-out\linux-arm64` (build em `G:\tools\arm64-cross\mgs5-host-build`). O container/WSL de 2 GB estourou no PCH (`-j4`) e o build foi feito no host com ~3,5 GB livres; `CMAKE_SUPPRESS_REGENERATION=ON` evitou reconfiguração no build.
- **Smoke QEMU arm64 (sem GPU):** `rexglue --help` sob `qemu-user` (`rexglue-arm64-base`) imprimiu o help e saiu 0; `mgs5` com `SDL_VIDEODRIVER=dummy` carregou os 12 módulos AArch64 (`rexfilesystem`, `rexhid`, `rexapu`, `rexui`, `rexgpu`, `rexxam`, `rexxbdm`, `rexkernel`, `rexapu-sdl3`, `rexhid-sdl3`, `rexui-sdl3`, `rexgpu-xenos-vulkan`), inicializou input e `SDL video driver: dummy`, e falhou como esperado em `rexui` por não haver display (`module 'rexui' failed to init, the app needs a window...`). Execução real/FPS exige host/VM Linux ARM64 com Vulkan/GPU; QEMU serve só para loader/smoke.
- **Ambiente:** `.wslconfig` original (2 GB/2 CPUs/swap 0) restaurado, `G:\wsl-swap.vhdx` removido e Docker Desktop reiniciado ao final; scripts em `docs/arm64-cross/`.
- **Limitações:** o binário AArch64 ainda precisa de host/VM ARM64 com Vulkan para abrir
  janela/medir FPS; `qemu-user` serve só para smoke de loader/execução inicial (o sysroot
  tem Vulkan loader, mas não ICD/GPU). Para Switch continuam necessários camada libnx,
  backend deko3d/Vulkan e escala de resolução <1×. O build em container exige memória
  suficiente no VM Docker: com `.wslconfig` em 2 GB/2 CPUs/swap 0 o PCH do `mgs5_recompiled`
  derrubou o engine; a tentativa de 3 GB/4 CPUs + swap de 4 GB não foi viável no host de
  16 GB, então o `mgs5` foi compilado no host Windows e o `.wslconfig` original restaurado.

## Android ARM64 — bloqueios atuais

- `ANDROID_HOME=G:\Nova pasta\android_S` contém NDK `27.1.12297006` e `28.2.13676358`;
  ambos usam Clang 19 (o SDK exige Clang >= 20).
- O código Android do SDK v0.11 está incompleto: `src/base/threading_posix.cpp` inclui
  `<rex/main_android.h>`, que não existe no repositório; não há camada de app/Activity
  Android nem backend gráfico Android integrado.

Próximos passos: obter NDK com Clang >= 20 (ou compilar com toolchain própria + sysroot
Android), criar `include/rex/main_android.h` e a camada de entrada Android/SDL3/EGL-Vulkan,
depois compilar e testar em dispositivo/emulador ARM64.

## Nintendo Switch — bloqueios atuais

- `C:\devkitPro` tem `devkitA64` (GCC 16.1) e `libnx`, mas **não** tem `deko3d`.
- ReXGlue v0.11 exige Clang >= 20 e não tem backend/plataforma Switch; não há suporte a
  `libnx` (threads/FS/HID/Áudio) nem renderer `deko3d` no SDK.
- Port necessário: camada de plataforma libnx + backend de renderer (deko3d ou
  Vulkan/alternativa) + pipeline de shaders + orçamento de memória/banda (4 GB
  compartilhados) + perfis portátil/docked + resolução interna baixa (o teste de
  `ui.video_mode_*` mostrou que 640×480 só altera o display/presenter: o guest frontbuffer
  continua 1280×720 e o FPS ~37,3 não muda; escala <1× real em `gpu.resolution_scale_*` é
  alteração estrutural do renderer).
- Dados de CPU no host (i3-10100F): 23,7 fps em 8 threads lógicos; 16,5 fps em 3 núcleos
  físicos (`0x15`, ~2,7 núcleos ocupados). Com a otimização de host da Fase 3
  (`gpu.xenos.execute_unclipped_draw_vs_on_cpu = true`), o boot/loading sobe para ~37 fps e o
  prólogo jogável para ~27,3 fps (CPU ~541%); o gargalo restante no host é GPU (~98–100%).
  Os A57 do Switch são muito mais lentos que o i3, então o port ainda exigirá otimizações
  profundas de CPU/codegen, resolução interna <1× e backend deko3d/Vulkan.

## Windows ARM64

- Windows Kits têm headers/libs ARM64, mas o MSVC instalado não tem CRT ARM64 em
  `VC\Tools\MSVC\...\lib\arm64` (apenas `clang_rt*`), então `win-arm64` não linka. Além
  disso o host x64 não executa binários ARM64; seria necessário instalar os componentes
  ARM64 do Visual Studio e ter dispositivo/CI ARM64.
