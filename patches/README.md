# Patches locais do ReXGlue SDK (v0.11.0) para MGS5

O SDK usado no spike fica em `G:\tools\rexglue-sdk` (fora do repositório do jogo). Estes patches registram as alterações locais feitas nele.

## `rexglue-mgs5-runtime-fixes.patch` (manter)

Correções necessárias para o MGS5 bootar/carregar conteúdo sem crash no ReXGlue v0.11.0:

- `include/rex/kernel/guest_allocator.h`, `src/kernel/workspace_heap.cpp`, `src/kernel/process.cpp`:
  - `WorkspaceHeap::Reinitialize(size)` troca a faixa comprometida in-place; `TitleState::CreateWorkspace` deixa de substituir o objeto `WorkspaceHeap`, preservando a referência guardada em `XAMTitle::workspace` (evitava crash `XamAlloc`/`XamFree` com ponteiro `0xcdcd...` durante a checagem de dados instalados/loading).
- `src/xam/xam_enum.cpp`:
  - `XamEnumerate` aceita `flags` não-zero (o MGS5 passa flags diferentes de zero); removido `REX_ASSERT(flags == 0)` que abortava o boot em Debug.

Aplicar (no checkout do SDK, antes dos patches temporários):

```powershell
git -C G:\tools\rexglue-sdk apply G:\pro\recomp\patches\rexglue-mgs5-runtime-fixes.patch
```

## `rexglue-mgs5-debug-instrumentation.patch` (temporário — remover na limpeza da Fase 2)

Instrumentação de diagnóstico usada na validação; não faz parte da implementação final:

- `src/gpu/xenos/d3d12/command_processor.cpp`: log `[dbg-swap]` a cada swap (primeiros 10 e depois a cada 100).
- `src/gpu/xenos/host/d3d12/d3d12_presenter.cpp`: dump de backbuffer D3D12 para PPM via `REX_DUMP_FRAME`/`REX_DUMP_PATH` (usado para capturar frames offscreen).
- `src/xam/xam_input.cpp`: test harness com streams independentes (`REX_TEST_AUTO_A..I_*: `START_MS`, `PERIOD_MS`, `HOLD_MS`, `COUNT`, `MASK` hex e eixos opcionais `LX/LY/RX/RY` int16) que injetam botões/sticks em `XamInputGetState` para automação sem roubar foco (ex.: `MASK=1000` = A, `MASK=10` = Start, `RY=30000` = right stick para cima).
- `src/xam/xam_ui.cpp`: `REX_TEST_AUTO_KEYBOARD_TEXT` responde automaticamente ao prompt `XamShowKeyboardUI` (ex.: nome `Snake`) sem depender de foco/teclado do host.

## Build do SDK (Debug + Release)

Requer Vulkan SDK 1.4.313+ em `VULKAN_SDK` (no ambiente local `G:\VulkanSDK\1.4.370.0`; foi necessário backportar `VK_KHR_portability_subset` no `vulkan_beta.h` 1.4.370) e Clang 23/Ninja no PATH:

```powershell
cmake --preset win-amd64 -DREXGLUE_BUILD_TESTS=OFF -DREXGLUE_ENABLE_TRACY=OFF
cmake --build out/build/win-amd64 --config Release --target install -j 4
cmake --build out/build/win-amd64 --config Debug --target install -j 4   # necessário para projetos Debug
```

Os dois configs (Debug e Release) precisam ser instalados; o projeto `mgs5` Debug linka as DLLs Debug (`*d.dll`).
