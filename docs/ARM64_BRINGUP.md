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
  compartilhados) + perfis portátil/docked + resolução interna baixa (hoje o controle
  prático sem alterar o renderer é `ui.video_mode_*`, mínimo 640×480, com upscale para a
  janela; escala <1× real em `gpu.resolution_scale_*` é alteração estrutural).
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
