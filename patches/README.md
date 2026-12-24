# Patches locais do ReXGlue SDK (v0.11.0) para MGS5

O SDK usado no spike fica em `G:\tools\rexglue-sdk` (fora do repositório do jogo). Os patches abaixo registram as alterações locais mantidas no SDK.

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

## `rexglue-mgs5-codegen-fix.patch` (manter)

Corrige um bug do gerador do ReXGlue v0.11.0 exposto pelo MGS5 (`sub_840269A0`):

- `src/codegen/function_graph.cpp`: `FunctionGraph::GetFunctionContaining(addr)` verificava apenas a
  função imediatamente anterior por endereço-base. Quando uma função possui blocos out-of-line depois
  de outros entry points (como `0x84026B20` em `sub_840269A0`), a busca retornava `nullptr`;
  `ClassifyTarget` classificava branches condicionais internos (`0x84026B28 -> 0x84026B38` e
  `0x84026B34 -> 0x84026B3C`) como `kUnknown` e emitia `REXCPU_FATAL`, causando `SIGABRT` ao entrar na
  tela de nome/aniversário do prólogo. A busca agora percorre os candidatos anteriores até encontrar
  a função que contém o endereço.
- `tests/unit/codegen/function_scanner_test.cpp`: teste de regressão cobrindo um bloco out-of-line
  atrás de outro entry point com branches condicionais para labels internos.

Aplicar (no checkout do SDK, antes ou depois do runtime-fixes; arquivos disjuntos):

```powershell
git -C G:\tools\rexglue-sdk apply G:\pro\recomp\patches\rexglue-mgs5-codegen-fix.patch
```

Depois, reconstruir/instalar o SDK e rodar `rexglue codegen` novamente para regenerar o C++
com os branches resolvidos.

## `rexglue-mgs5-runtime-perf.patch` (manter)

Otimização de runtime medida na Fase 3 (host x86-64; também ajuda o port ARM64):

- `src/kernel/kernel_thread.cpp`: `KernelThread::WriteKernelTime()` era chamado em toda espera,
  delay e yield e fazia `GetCurrentThreadCPUTime()` → `GetThreadTimes` → syscall
  `NtQueryInformationThread` (~17% das amostras de CPU no boot). Agora há um cache `thread_local`
  (`steady_clock`) que atualiza `kernel_time` no máximo a cada 1 ms por thread e força a consulta
  exata em `WriteExitState()`. O hotspot de syscall desapareceu; FPS não muda, CPU do host cai.
- O `MaybeYield()` híbrido (`YieldProcessor` + yield a cada 32) foi experimentado e revertido por
  não ter ganho consistente de FPS; `MaybeYield()` permanece `SwitchToThread()`.

Aplicar (no checkout do SDK):

```powershell
git -C G:\tools\rexglue-sdk apply G:\pro\recomp\patches\rexglue-mgs5-runtime-perf.patch
```

## `rexglue-mgs5-vulkan-dump-source-tiles.patch` (manter)

Otimização de GPU medida na Fase 3 (boot/loading Vulkan, 1280×720, Release, i3-10100F + RX550:
40,0 → 41,4 fps, +3,5%; screenshot pixel-idêntico ao baseline):

- `src/gpu/xenos/vulkan/render_target_cache.{cpp,h}`: o shader de dump EDRAM (host render target →
  buffer EDRAM) fazia uma divisão inteira em runtime por invocação
  (`tile_index / source_pitch_tiles`; o pitch em tiles não é potência de 2). Agora o host calcula
  a linha/coluna do tile inicial na RT de origem uma vez por dispatch e passa por push constants
  (`DumpSourceTiles`), e o shader só soma às coordenadas do tile do dispatch.
- Medições de apoio: o dump custa ~2× mais por invocação que a cópia do resolve; pular o dump
  renderia até +15,8% (teto de um direct resolve real); cache de validade de dump não é viável
  (só 0,4% dos grupos seriam evitáveis).
- A mesma divisão continua no shader de dump do D3D12 (`d3d12/render_target_cache.cpp`, DXBC
  `OpUDiv`) — portar se o D3D12 voltar a ser usado.

Aplicar (no checkout do SDK, antes ou depois dos demais; arquivos disjuntos):

```powershell
git -C G:\tools\rexglue-sdk apply G:\pro\recomp\patches\rexglue-mgs5-vulkan-dump-source-tiles.patch
```

## Instrumentação temporária (removida na limpeza da Fase 2)

Durante 2C–2E o SDK local teve instrumentação temporária para diagnóstico/automação:
`[dbg-swap]` e dump de backbuffer D3D12 (`REX_DUMP_FRAME`/`REX_DUMP_PATH`), harness de input
(`REX_TEST_AUTO_A..I_*`, eixos `LX/LY/RX/RY`) e resposta automática do prompt
`XamShowKeyboardUI` (`REX_TEST_AUTO_KEYBOARD_TEXT`).

Ela foi **removida do SDK** na limpeza (e reaplicada apenas durante as validações finais de gameplay
das Fases 2 e 3, sendo removida novamente em seguida): o diff local agora contém apenas
`rexglue-mgs5-runtime-fixes.patch` + `rexglue-mgs5-codegen-fix.patch` +
`rexglue-mgs5-runtime-perf.patch`, e as DLLs Release/Debug instaladas (`rexxam`, `rexgpu-xenos-d3d12`,
`rexbase`, `rexkernel`) estão sem instrumentação. Se precisar reproduzir os testes automatizados
antigos, o patch temporário está no histórico do git do repositório (commits até `f824acc`, arquivo
`patches/rexglue-mgs5-debug-instrumentation.patch`).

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
