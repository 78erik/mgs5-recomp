# MGS5 Recomp - Project State

## Caminho atual (Fase 2 — ReXGlue)

- **Runtime principal:** projeto `rexglue_mgs5/` (ReXGlue SDK v0.11.0 + GPU Xenos emulada,
  backend padrão **Vulkan** com D3D12 selecionável por `--gpu.driver=d3d12`) em
  `G:\pro\recomp\rexglue_mgs5`; fontes/CMake/manifesto/resources/launcher versionados no repo.
- **Fluxo verificado no Release (2026-12-21):** boot → diálogos → abertura/créditos → título
  (`PRESS START BUTTON`) → perfil (nome via `XamShowKeyboardUI` + aniversário) → cutscene in-engine
  → **CUSTOMIZE > AVATAR** (`OK` + `Use this avatar? → Yes`) → loading → **Prologue: Awakening**
  (hospital vermelho, médico, cutscene e visão em primeira pessoa no quarto), sem erros/crash no log.
  Save persistente em `user/.../00000001/TPP_SAVE_DATA`.
- **Input/gameplay:** controle USB/XInput reconhecido (`sdl3,xinput`, 580 mappings); right stick/câmera,
  perfil/avatar e gameplay contínuo validados (save → CONTINUE → loading → prólogo jogável com
  Snake rastejando/HUD/câmera/crawl até a porta, `capturas/release_gameplay/`). A injeção usou o
  harness temporário reaplicado só no teste e removido em seguida; passada manual com controle físico
  é opcional.
- **Abertura/“texturas bugadas”:** investigado — créditos sobre hospital desfocado e despertar com
  visão turva são DOF/efeito cinematográfico intencional; hospital/prólogo renderiza nítido.
- **Desempenho e otimização (Fase 3, 2026-12-21):** o FPS no host é limitado por GPU (engine 3D ~98–100% via PDH; `msUntilRenderComplete` ≈ intervalo do frame; reduzir janela/video mode não muda FPS). Com `gpu.xenos.execute_unclipped_draw_vs_on_cpu = true` em `resources/mgs5.toml` (estima `max_y` de draws sem clip rodando o VS na CPU e encolhe a altura usada do render target/EDRAM), PresentMon 1280×720/vsync off no i3-10100F + RX550: **boot/loading 23,6–23,7 → 37,0–37,2 fps** (CPU ~530–539% → ~416–446%) e **prólogo jogável 19,05 → 27,30 fps (+43%)** (CPU 592% → 541%, renderDone 47,3 → 30,3 ms). `--gpu.xenos.execute_unclipped_draw_vs_on_cpu=false` volta a ~24 fps. Sem o default, o baseline antigo era boot 23,7 fps / 3 núcleos 14,5–16,1 fps (~260–270% CPU); `app.cache_root` habilitado (sem ganho de FPS sustentado); flags de codegen `*_as_local` e `-march=native` descartadas.
- **Fixes/otimizações do SDK:** `patches/rexglue-mgs5-runtime-fixes.patch` (`WorkspaceHeap::Reinitialize`, `XamEnumerate`), `patches/rexglue-mgs5-codegen-fix.patch` (`GetFunctionContaining` + teste de regressão) e `patches/rexglue-mgs5-runtime-perf.patch` (`KernelThread::WriteKernelTime` limitado a 1 ms por thread via QPC/steady_clock, com atualização exata na saída; removeu o syscall `NtQueryInformationThread`/~17% das amostras). O `MaybeYield` híbrido foi testado e revertido (sem ganho consistente). A instrumentação temporária (`REX_TEST_AUTO_*`, `[dbg-swap]`, `REX_DUMP_FRAME`) foi reaplicada só para validar gameplay e **removida** novamente; DLLs Release/Debug limpas reinstaladas/verificadas sem strings.
- **Validação final:** Release e Debug limpos buildam e passam smoke; Release limpo com config padrão (sem flags): **37,14 fps / CPU 432% / 0 erros** no boot (PresentMon, janela 1280×720); Debug limpo sobe e carrega `rexkerneld.dll`. Gameplay medido com harness temporário (removido depois): 27,30 fps (vscpu) vs 19,05 fps (base), sem erros.
- **Codegen:** bug dos branches internos de `sub_840269A0` corrigido no gerador (`GetFunctionContaining`
  percorre candidatos anteriores; patch `patches/rexglue-mgs5-codegen-fix.patch` + teste de regressão);
  `rexglue codegen` regenerou 1176 arquivos sem alterações de conteúdo e sem avisos de branch não resolvido.
- **Port ARM64/Switch:** cross-compile nativo x86-64 → `linux-arm64` validado: SDK completo (961/961 alvos em 531 s; 16 `librex*.so` + `rexglue` ELF64 AArch64 em `G:\tools\rexglue-sdk-arm64-cross-out`) e `mgs5` Linux ARM64 (592 passos em ~34 min no host Windows com Clang 23 cross/`ld.lld`; PIE 134.947.384 B; runtime 16 `librex*.so` + `libSDL3.so.0` em `G:\tools\rexglue-mgs5-arm64-out\linux-arm64`); scripts reproduzíveis em `docs/arm64-cross/` (ver `docs/ARM64_BRINGUP.md`). Smoke `qemu-user`: `rexglue --help` ok e `mgs5` carrega os 12 módulos AArch64/SDL dummy até `rexui` sem display. Ainda não há host/VM ARM64 com Vulkan para executar/medir FPS. Bloqueios restantes: Android NDK 27/28 usa Clang 19 (<20) e falta `rex/main_android.h` + camada Android; Switch sem backend libnx/deko3d no SDK v0.11 e devkitA64 GCC16.1 sem deko3d; Windows ARM64 sem CRT MSVC; escala interna <1× é alteração estrutural do renderer.
- **Backend Vulkan adotado e medido (2026-12-22):** `resources/mgs5.toml` passa a usar
  `[gpu] driver = "vulkan"` (D3D12 preservado via `--gpu.driver=d3d12`). Medição de FPS por logger
  temporário no handler de swap do command processor (removido após a medição): boot/loading
  1280×720/vsync off, Release, i3-10100F + RX550 — **Vulkan ~40,0 fps vs D3D12 ~38,0 fps (+5%)**.
  O ganho é reproduzível no estado estacionário (39,8–40,0 vs 37,8–38,1). A troca mantém o caminho
  do host alinhado ao backend Vulkan do alvo ARM64.
- **Fase 3 — item 1 "resolve" (2026-12-23):** instrumentação temporária no cache de render targets
  Vulkan (removida) mostrou por frame ~56 resolves, ~65 dumps de EDRAM e ~24 host depth stores.
  Ablação: pular dump daria +15,8% (46,3 vs 40,0 fps), pular cópia +7,5%, pular depth store +2,1%;
  cache de validade de dump só evitaria 0,4% dos grupos (inviável). Causa apontada: divisão inteira
  em runtime por invocação no shader de dump (`tile_index / source_pitch_tiles`). Corrigido em
  `patches/rexglue-mgs5-vulkan-dump-source-tiles.patch` (host passa o tile inicial por push
  constants): **41,4 vs 40,0 fps (+3,5%)**, screenshot pixel-idêntico ao baseline, build limpo
  validado. A mesma divisão ainda existe no dump do D3D12 (não portado). Detalhes em
  `docs/PHASE3_PLAN.md`.
- **Fase 3 — item 2 "queries" (2026-12-24):** o SDK já implementa occlusion queries reais
  (Vulkan/D3D12, `occlusion_query_enable = true`) com fallback para a contagem fake; a leitura do
  resultado é síncrona (`EndSubmission` + `AwaitAllQueueOperationsCompletion` por query).
  Instrumentação temporária (removida) em boot/loading e prólogo jogável (harness de input
  reaplicado só para o teste): **`EVENT_WRITE_ZPD` = 0 e `EVENT_WRITE_EXT` = 0 no run inteiro** —
  o jogo não usa occlusion queries nesse trajeto; nada a otimizar aqui por ora. De passagem,
  medido o prólogo jogável no Vulkan: **28,1 fps** (D3D12 antigo 27,3). Se cenas futuras usarem
  queries, trocar o sync por query por readback assíncrono/em lote.
- **Fase 3 — item 3 "resolução" <1× (2026-12-24):** implementado como mecanismo **opcional**
  (`gpu.resolution_downscale`, Range 1–2, padrão **1 = nativo**; patch
  `patches/rexglue-mgs5-vulkan-resolution-downscale.patch`, só Vulkan). Com `=2`: RTs host,
  viewport/scissor, clear rects e transfers ficam em meia resolução; dump lê o RT host em
  `source_pixel >> 1` (upscale nearest no EDRAM guest) e `host_depth_store` recebe patch automático
  dos `OpImageFetch`. Medido: boot **~73 fps vs 41,4 (+76%)**, prólogo **~44,5 vs 28,1 (+58%)**;
  tela de UI do boot visualmente correta. **Limitação conhecida:** a cena 3D do gameplay mostra
  artefato em blocos (~20×16 px) com `downscale=2` (UI/HUD ok) — causa raiz não investigada a
  fundo (candidatos: transfers MSAA↔1x; há 7–8 transfers 4x↔1x pitch 13 por frame). Por isso o
  padrão permanece nativo no PC; útil para o Switch (alvo ~480p) quando o artefato 3D for
  resolvido.
- **Fase 3 — item 1 "resolve" continuação (2026-12-24):** o shader de transferência ainda fazia
  divisão inteira em runtime por fragmento (`source_tile_index / source_pitch_tiles` e o mesmo
  no `host_depth_source`); trocado por recíproco exato `ceil(2^20 / pitch)` via push constants
  (`patches/rexglue-mgs5-vulkan-transfer-pitch-magic.patch`, aplicar após dump-source-tiles e
  resolution-downscale). Medido: boot **44,6 vs 41,4 fps (+7,7%)**, prólogo **~29,4 vs 28,1 fps
  (+4,5%)** com 3D/HUD corretos, screenshot de boot sem diferenças >30. Resultado negativo
  revertido: limitar `renderArea` de render passes (load/store 3–7× menor) não mudou FPS.
- **Fase 3 — item 1 "resolve" investigação (2026-12-24, sem código novo):** ablação mostra que o
  trabalho de compute do dump vale ~10,8% do boot e as divisões restantes dos SPIR-V pré-compilados
  ~4,3% (teto). Rejeitados: layout GENERAL (−23%), grupo do dump, barreira RAR entre dumps (sem
  efeito). Memexport usa o caminho síncrono em 92–98% das leituras (~3,6%; exige mudar coerência).
  Próxima alavanca: direct resolve (+10–15%, projeto grande) — decisão pendente. Ver
  `docs/PHASE3_PLAN.md`, "Item 1 (continuação 2)".
- **Fase 3 — direct resolve revertido (2026-12-24):** implementado para 32 bpp 1x (shader SPIR-V
  próprio, elegibilidade estrita). Ganho medido pequeno: boot 44,5 → 44,9 fps (+0,9%), prólogo
  +0,7% a +3%; imagem dentro do ruído. Decisão do usuário: revertido. Dedupe de dumps rejeitado (1,7%
  redundante). Ablação de draws: sem draws o boot vai a 67,9 fps (+53%), ou seja, ~34% do frame são
  draws e ~2/3 são trabalho fora dos draws. Ver `docs/PHASE3_PLAN.md`, "Item 1 (continuação 3)".
- **Fase 3 — perfil por categoria (2026-12-24, sem código novo):** ablações no boot (base 44,5 fps):
  transfers/clears ~26% do frame (sem eles 60,3 fps), draws ~34%, dump ~10%, copy ~8%. Transfers
  cobrem ~23 milhões de px por frame (~25× a tela), com ~21 retângulos grandes (256 mil–1 milhão px)
  por frame respondendo por ~54% da área. Origem (2026-12-24): ping-pong do depth da base 0 entre
  1x e 2x MSAA (~62% dos tiles), ~3,1 ms no depth e ~2,1 ms na cor.
- **Fase 3 — pular transfer de volta revertido (2026-12-24):** checagem exata de ownership (dono anterior,
  base/pitch/formato, sem escrita de depth ou stencil) pulou 0 de 30.000 transfers, porque o stencil
  ligado invalida todo candidato. Teto inseguro (só `z_write`, 21% pulados) deu 44,5 → 44,6 fps, sem
  ganho medível. Revertido. Ver `docs/PHASE3_PLAN.md`, "Origem dos transfers grandes".
- **Fase 3 — ping-pong de depth decomposto (2026-12-24, sem código novo):** pular só os draws dos transfers
  de depth dá 44,6 → 50,0 fps (~2,4 ms de ~3,1 ms). A scissor não limita a cobertura, e os transfers
  começam na linha 0 com limite só superior de Y. Medição de cobertura: os ~46,8 mil eventos vêm de draws
  de 1–2 rects que cobrem a altura inteira da banda, então transfer parcial por linhas não economiza nada.
  Sobrescrita exata (quads `ALWAYS` + `z_write`) teria teto ~2%. Ping-pong exige mudar a representação do
  depth entre MSAA 1x e 2x (projeto grande). Ver `docs/PHASE3_PLAN.md`, "Decomposição do custo".
- **Aberto:** passada manual opcional com controle físico; port ARM64/Switch real (host/VM Linux ARM64 nativo, Android com Clang ≥20 + camada Android, backend libnx/deko3d), artefato 3D do `resolution_downscale=2` (experimental, padrão nativo) e orçamento de CPU/GPU do Switch; próximas alavancas GPU em `PHASE3_PLAN.md`. Ver `docs/PHASE3_PLAN.md`.

_O runtime custom legado (`src/main.cpp` + `src/hle_stubs.cpp`, headless) permanece como
referência/fallback; o estado histórico dele segue abaixo._

## Current Phase
Phase 2 bring-up: Windows x86-64 recompiled runtime boots through the opening demo/title screen and enters the first mission (`s10010`).

Verified flow (Debug build, 2026-12-20):
- Boot logo/state sequences -> `Seq_Demo_StartTitle` -> `Seq_Demo_StartHasTitleMission`.
- Opening demo -> title prompt (`title_sequence.StartPressStartMenu`) -> title menu (`Seq_Game_PushStart` -> `Seq_Game_TitleMenu`).
- `GameStart` -> `Seq_Demo_CheckDlc` -> `Seq_Game_ChunkLoading` -> `Seq_Game_ChunkInstalled` -> `TppMission.Load` -> `Seq_Mission_Prepare` (mission `s10010`).
- `Seq_Demo_Flashback` -> `Seq_Demo_FewDaysLater0` -> `Seq_Game_FewDaysLater0` -> `Seq_Demo_FewDaysLater1` -> `Seq_Game_FewDaysLater1` -> `Seq_Demo_FewDaysLater2_NG0` (mission gameplay/cutscene progression running).

## Target
- Primary: Android (ARM64) via ReXGlue (proven path)
- Secondary: Nintendo Switch (ARM64, homebrew) via ReXGlue + deko3d
- Source console: Xbox 360 (PowerPC -> recompiled)
- Pilot: Metal Gear Solid V: The Phantom Pain (Xbox 360, TU11, title `0x4B4E085E`)
- Current bring-up host: Windows x86-64 (`build/mgs5_recomp.exe`, Debug)

## Game Files
- Root: `G:\pro\recomp\game\Metal Gear Solid V The Phantom Pain`
- XEX: `Metal Gear Solid V The Phantom Pain\Default.xex`
- Title ID: `4B4E085E` | TU11 (`tu00000011_00000000`)
- Dumped image: `mgs5_image.bin` (base `0x82000000`)

## Build / Run
- Configure/build: `cmake -S . -B build` then `G:\tools\ninja\ninja.exe -C build -j 4`
- Run wrapper: `python -X utf8 C:\Users\eriks\AppData\Local\Temp\opencode\run_mgs.py <tag> <secs>`
- Guest memory layout (`src/main.cpp`): 512 MB physical RAM shared at `0x40000000`/`0xA0000000`/`0xC0000000`/`0xE0000000`; 4 KB guest heap at `0x00000000..0x3FFFFFFF`; image at `0x82000000`; stack/TLS at `0x8C000000`/`0x8C200000` (`r1=0x8C1FF000`, `r13=0x8C000000`).
- Timebase/HLE: `mftb` uses host QPC scaled to 49.875 MHz (`KeQueryPerformanceFrequency = 49875000`); guest sync primitives/spinlocks use host mutexes keyed by guest object; XContent/STFS + host file I/O implemented in `src/hle_stubs.cpp`.
- Test input env: `MGS_INPUT_SCRIPT`, `MGS_LIVE_INPUT_FILE` (`<start_ms>,<dur_ms>,<buttons_hex>,<thumb_hex>;...`; buttons big-endian at `state+4/+5`, thumb_ly at `+10/+11`), `MGS_NOINPUT` disables scripted input.

## Recompiler / Generated Code
- Generated tree: `generated/mgs5` (734 files, ~605 MB, 186,799 functions; XenonRecomp Phase 1 + post-patches).
- Post-patches applied by local tooling (`tools/`): dropped-instruction handlers (`lvehx`, `vcfpuxws128`, update-form loads/stores, `subfze`), `bdzf`/`bdnzt` switch branches, `vupkd3d128`/`vpkd3d128` D3D pack/unpack, switch tables, 431 tail-call block helpers (`generated/mgs5/ppc_tail_helpers.cpp`), manual guards, host setjmp/longjmp implementation for the Xbox CRT/Lua protected calls.
- Remaining warning: `tools/` and `generated/` are local (ignored by git); regenerate/re-apply tooling after a fresh XenonRecomp run.

## HLE / Runtime Notes
- Real HLE stubs live in `src/hle_stubs.cpp` (kernel/XAM, file I/O, content/save, input, XAudio2/XMA entry points, threads/events/timers). `hle/` contains interface skeletons only.
- Audio stream readiness still uses the game's 120-update fallback when the XMA stream component is not ready; no permanent SoundSystem bypass remains.
- Compatibility workarounds currently retained until real host implementations cover them: Lua-level first-run brightness calibration skip and boot DLC check bypass in `hle_patch_lua_inplace`/`hle_patch_lua_text`.
- Debug build is very slow (~1 fps during opening demo); Release build (`build_rel`) is partial.
- Input is script-driven for automated bring-up; a host gamepad/keyboard backend for real `XamInputGetState` is not yet implemented in `hle/src/input_xam.cpp`.

## Crashes
See `docs/CRASH_TRIAGE.md`. No active crash in the verified boot-to-mission path.


## Atualização 2026-12-25 — depth 1x↔4x lazy/cached

Implementado no SDK (`G:\tools\rexglue-sdk`) como otimização estrutural "não segura"
(`gpu.xenos.depth_msaa_lazy_conversion`, padrão true): trocas de ownership de depth entre
RTs 1x/4x MSAA (mesma base/pitch/formato) não emitem transfer e ambas as representações
são mantidas em cache. Elimina o ping-pong de depth (~62% dos tiles transferidos). A/B e
rollback via cvar. Documentado em `docs/PHASE3_PLAN.md`.
