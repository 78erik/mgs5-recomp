# Patches locais do ReXGlue SDK (v0.11.0) para MGS5

O SDK usado no spike fica em `G:\tools\rexglue-sdk` (fora do repositório do jogo). Este patch registra a única alteração local mantida no SDK.

## `rexglue-mgs5-runtime-fixes.patch` (manter)

Correções necessárias para o MGS5 bootar/carregar conteúdo sem crash no ReXGlue v0.11.0:

- `include/rex/kernel/guest_allocator.h`, `src/kernel/workspace_heap.cpp`, `src/kernel/process.cpp`:
  - `WorkspaceHeap::Reinitialize(size)` troca a faixa comprometida in-place; `TitleState::CreateWorkspace` deixa de substituir o objeto `WorkspaceHeap`, preservando a referência guardada em `XAMTitle::workspace` (evitava crash `XamAlloc`/`XamFree` com ponteiro `0xcdcd...` durante a checagem de dados instalados/loading).
- `src/xam/xam_enum.cpp`:
  - `XamEnumerate` aceita `flags` não-zero (o MGS5 passa flags diferentes de zero); removido `REX_ASSERT(flags == 0)` que abortava o boot em Debug.

Aplicar (no checkout do SDK):

```powershell
git -C G:\tools\rexglue-sdk apply G:\pro\recomp\patches\rexglue-mgs5-runtime-fixes.patch
```

## Instrumentação temporária (removida na limpeza da Fase 2)

Durante 2C–2E o SDK local teve instrumentação temporária para diagnóstico/automação:
`[dbg-swap]` e dump de backbuffer D3D12 (`REX_DUMP_FRAME`/`REX_DUMP_PATH`), harness de input
(`REX_TEST_AUTO_A..I_*`, eixos `LX/LY/RX/RY`) e resposta automática do prompt
`XamShowKeyboardUI` (`REX_TEST_AUTO_KEYBOARD_TEXT`).

Ela foi **removida do SDK** na limpeza: o diff local agora contém apenas
`rexglue-mgs5-runtime-fixes.patch`, e as DLLs Release/Debug instaladas (`rexxam`,
`rexgpu-xenos-d3d12`) foram recompiladas sem instrumentação. Se precisar reproduzir os testes
automatizados antigos, o patch temporário está no histórico do git do repositório
(commits até `f824acc`).

## Build do SDK (Debug + Release)

Requer Vulkan SDK 1.4.313+ em `VULKAN_SDK` (no ambiente local `G:\VulkanSDK\1.4.370.0`; foi
necessário backportar `VK_KHR_portability_subset` no `vulkan_beta.h` 1.4.370) e Clang 23/Ninja
no PATH:

```powershell
cmake --preset win-amd64 -DREXGLUE_BUILD_TESTS=OFF -DREXGLUE_ENABLE_TRACY=OFF
cmake --build out/build/win-amd64 --config Release --target install -j 4
cmake --build out/build/win-amd64 --config Debug --target install -j 4   # necessário para projetos Debug
```

Os dois configs (Debug e Release) precisam ser instalados; o projeto `mgs5` Debug linka as DLLs
Debug (`*d.dll`).
