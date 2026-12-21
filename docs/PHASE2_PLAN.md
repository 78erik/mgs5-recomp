# Plano da Fase 2 — Bring-up visual ("primeira missão visível")

**Escopo desta fase:** transformar o runtime x86-64 que hoje roda *headless* (lógica de boot → título → missão `s10010` já validada) em um executável que abre janela, renderiza imagens reais do jogo e permite controlar o prólogo com input real.

**Base atual:** Fase 2A concluída no commit `d85a458` (build Debug, Windows x86-64):
- Boot → `Seq_Demo_StartTitle` → demo de abertura → título → menu → `GameStart` → `TppMission.Load` (`s10010`) → `Seq_Game_FewDaysLater0` → `Seq_Game_FewDaysLater1` aguardando right stick para cima.
- GPU atual é apenas *handshake*: consome ring PM4, trata waits/eventos/scratch/interrupções/vblank e `VdSwap` incrementa contador; draws/shader/estado são ignorados (`src/hle_stubs.cpp`, seam de GPU).
- Ferramentas locais disponíveis: `G:\tools\rexglue-sdk` (inclui `src/gpu/xenos` com host D3D12/Vulkan, command processor, pipeline, shaders), `G:\tools\XenosRecomp`, `G:\tools\XenonRecomp`.

**Fora de escopo (Fase 3+):** áudio real (XMA/XAudio2; fallback atual de 120 updates permanece, só mexer se bloquear a Fase 2), desempenho 60 fps, mundo aberto completo, save completo, online/FOB, cutscenes em vídeo (a menos que apareçam como bloqueio no caminho do título/prólogo), pacotes Android/Switch.

---

## Resumo das subfases

| Subfase | Objetivo | Duração estimada* | Entregável | Critério de saída |
|---|---|---|---|---|
| **2A** | Bring-up lógico headless | ✅ concluída | Boot → título → missão `s10010` sem bypass | Validado em `final2` e commitado |
| **2B** | Fundação do renderer + spike de integração | 1–2 semanas | ADR de arquitetura + janela com clear/triângulo apresentando | Renderer compila/roda no projeto; decisão de integração documentada |
| **2C** | Command processor Xenos + apresentação de frames | 2–4 semanas | Driver Xenos consumindo o ring real e apresentando `VdSwap` | Primeiro frame real do jogo (logo/boot) visível e capturável em PNG |
| **2D** | Render 2D/UI: boot, título e menu | 2–4 semanas | Telas iniciais renderizadas | Título e menu visíveis e navegáveis; fluxo até `GameStart` preservado |
| **2E** | Render 3D da missão `s10010` | 3–6 semanas | Cena 3D do prólogo renderizada | Cutscene e gameplay do prólogo visíveis e interativos |
| **2F** | Input real, Release e fechamento | 2–3 semanas | Build Release + input host + smoke test visual | Fluxo completo validado em Release, documentado e sem regressões |

\* Estimativa para 1–2 devs; subfases podem se sobrepor (ex.: shaders em paralelo a pipeline/UI). Total aproximado: **10–19 semanas**.

---

## Subfase 2A — Bring-up lógico headless (concluída)

**Entregue:**
- Runtime + HLE em `src/hle_stubs.cpp`/`src/main.cpp`: kernel/XAM/FS/STFS, memória guest, threads/eventos/timers, timebase, Lua bridge, XInput script, save/content.
- GPU handshake: ring PM4, vblank 60 Hz, scratch/writeback/eventos/interrupções, `VdSwap` sintético.
- Boot validado até a missão `s10010` e gameplay interativo (`Seq_Game_FewDaysLater1`), incluindo remoção de bypass do SoundSystem e da injeção Lua de diagnóstico.
- Docs atualizados e `.gitignore` de artefatos locais.

**Dívidas conhecidas que alimentam 2B–2F:**
- Sem rasterização, shaders, texturas, render targets ou swapchain/present.
- Input só por script/env; áudio por fallback; workarounds Lua de brilho e DLC.
- Debug muito lento (~0,6–1 fps na abertura); `build_rel` parcial.
- `generated/` e `tools/` fora do git; instrumentação antiga espalhada em `ppc_recomp.545/546...` e prints no HLE.

---

## Subfase 2B — Fundação do renderer e spike de integração

**Objetivo:** decidir e provar como o runtime atual vai renderizar usando a pilha Xenos existente localmente, antes de investir semanas em draws.

**Tarefas:**
1. **Inventário técnico** de `G:\tools\rexglue-sdk\src\gpu\xenos` (command processor, shared memory, pipeline, host D3D12/Vulkan, shaders) e de `G:\tools\XenosRecomp`; identificar dependências de memória/GPU/kernel e licença.
2. **Definir arquitetura de integração** (ADR em `docs/`):
   - Opção A: plugar `xenos` (command processor + driver D3D12/Vulkan) no runtime atual, expondo memória física guest, ring buffer, callbacks `Vd*`/interrupções e storage de shaders.
   - Opção B: portar o runtime/HLE atual para a base do ReXGlue SDK e reaproveitar também kernel/XAM/renderer.
   - Critérios: menor risco no boot já validado, esforço de adaptação, suporte D3D12 vs Vulkan, manutenção futura.
3. **Build do renderer:** compilar a parte necessária do `rexglue-sdk`/`XenosRecomp` (Win x86-64), resolver dependências (DXC, shader compiler, bibliotecas gráficas).
4. **Spike visual mínimo:** criar janela + device (D3D12 primeiro; Vulkan como alternativa), limpar um render target e apresentar um frame sintético (clear/triângulo) dentro do executável do projeto.
5. **Harness de captura:** função de dump de framebuffer/RT para PNG/PPM (para inspeção mesmo sem janela visível) e contadores de frames apresentados.
6. **Orçamento de risco:** levantar limitações conhecidas do XenosRecomp (indexação dinâmica de registradores, constantes inteiras, control flow) e mapear impacto potencial no Fox Engine.

**Entregável:** ADR de arquitetura + build reprodutível do renderer + demo de janela/clear/triângulo a partir do executável do projeto.

**Critério de saída:** frame sintético apresentado em janela e capturável; lista de adaptações necessárias ao runtime atual; estimativa refinada de 2C–2D.

**Riscos:** dependências ocultas do ReXGlue (kernel/APU/threads) puxarem escopo demais → mitigar com spike de tempo fixo (~1 semana) e recorte mínimo da biblioteca; escolha errada de integração → validar com protótipo antes de refatorar.

---

## Subfase 2C — Command processor Xenos + apresentação de frames

**Objetivo:** substituir o handshake atual por um command processor real que consome o ring do jogo, executa draws/estado e apresenta o front buffer no `VdSwap`.

**Tarefas:**
1. **Integrar o command processor** ao ring buffer atual: packets PM4 reais, indirect buffers, waits/eventos/scratch/interrupções, sincronização CPU↔GPU, writeback e ordem de execução; preservar vblank.
2. **Memória compartilhada/endianness:** mapear memória física guest para o driver Xenos, translation de endereços, shared memory e EDRAM/resolve.
3. **Mapear os `Vd*` restantes** (`VdSwap`, `VdInitializeEngines`, `VdGetSystemCommandBuffer`, `VdRetrainEDRAM`, `VdPersistDisplay`, `VdQueryVideoMode` etc.) para o driver, mantendo semântica esperada pelo D3D9 do jogo.
4. **Swapchain + janela + present:** `XE_SWAP`/`VdSwap` reais apresentando o front buffer; tratar resize/fechamento e pacing de 30/60 Hz; fallback headless opcional para CI.
5. **Pipeline de shaders:** tradução/recompilação sob demanda dos shaders uCode do jogo (XenosRecomp → HLSL → DXIL/SPIR-V), cache em disco, registro de falhas em `docs/SHADER_LOG.md`.
6. **Diagnóstico controlado:** contadores de packets/draws, erros de shader, capturas condicionais por marco (sem spam em `.err`).

**Entregável:** driver Xenos ativo no runtime apresentando frames reais do boot/logo.

**Critério de saída:** primeiro frame real do jogo (logo ou clear do boot) é apresentado via `VdSwap` e o dump PNG corresponde ao estado esperado; boot lógico continua sem regressão; handshake fake não é mais necessário.

**Riscos:** tradução de shaders falhar em massa no Fox Engine → priorizar shaders de UI/2D primeiro e usar fallback visual; corrupção de memória/sincronização → manter modo headless comparável e testes de regressão dos marcadores de boot.

---

## Subfase 2D — Render 2D/UI: boot, título e menu

**Objetivo:** obter as primeiras telas reconhecíveis do jogo e validar todo o caminho visual até o menu de título.

**Tarefas:**
1. **Pipeline 2D/UI:** formatos de textura (tiled/untiled, swizzle, endianness), vertex fetch/declarações, samplers, blending, depth/stencil, scissor/viewport, render targets múltiplos e resolves.
2. **Shaders de UI/2D:** constantes e variantes usadas por fontes, sprites, vídeos/fundos e transições; corrigir tradutor conforme erros em `SHADER_LOG.md`.
3. **Occlusion queries/eventos:** substituir respostas fake por queries reais onde o jogo espera resultado de GPU (evitar loops ou culling errado).
4. **Validação visual por marcos:** capturas automáticas em `Seq_Demo_StartTitle`, prompt de título (`title_sequence.lua:156`), menu de título e pré-`GameStart`; comparar com referência (Xenia/360/PC nativo) apenas como sanity manual.
5. **Navegação visual:** confirmar que o fluxo com render real continua: título → `Seq_Game_PushStart` → `Seq_Game_TitleMenu` → `Seq_Demo_CheckDlc` → `Seq_Game_ChunkLoading` → `Seq_Game_ChunkInstalled`.

**Entregável:** boot/logos e telas de título/menu renderizadas em janela.

**Critério de saída:** título e menu visíveis, legíveis e navegáveis; transições de tela corretas; fluxo até `GameStart` preservado; lista priorizada de bugs visuais de UI/2D.

**Riscos:** formato de texturas/tiling do Xbox 360 gerar artefatos → usar dumps de textura e casos pequenos; shaders de UI com quirks de precisão → registrar e isolar por shader.

---

## Subfase 2E — Render 3D da missão `s10010`

**Objetivo:** renderizar a cena 3D do prólogo (cutscene e gameplay inicial) e destravar a progressão interativa.

**Tarefas:**
1. **Pipeline 3D:** conversão de índices/geometria, vertex declarations, texturas 3D/cubemaps/compressed, shadow maps, HDR/EDRAM, resolve, pós-processamento e múltiplos passes.
2. **Shaders complexos do Fox Engine:** atacar limitações do tradutor (indexação dinâmica de registradores, constantes inteiras, control flow, precisão de ALU/NaN/INF) guiado por `SHADER_LOG.md` e capturas de erro.
3. **Streaming e memória:** garantir upload/residência de assets/texturas/geometria do prólogo sem OOM/fragmentação; validar tempos de load e mundo visível.
4. **Iluminação, sombras, transparência e partículas:** corrigir artefatos visuais por ordem de impacto na cena.
5. **Culling/queries e sincronização:** occlusion queries reais, waits de GPU, eventos, readback de oclusão e predicação.
6. **Progressão interativa:** enviar right stick para cima em `Seq_Game_FewDaysLater1` (via script primeiro, depois input real em 2F) e validar continuação (`Seq_Demo_FewDaysLater2`, reações NG, próximos passos do prólogo).
7. **Debug visual:** contadores de draw por passe, wireframe/dump de RT sob flag, comparação de frames entre execuções.

**Entregável:** cutscene inicial (`Seq_Demo_Flashback` → `Seq_Demo_FewDaysLater0`) e gameplay do prólogo (`Seq_Game_FewDaysLater0/1`) renderizados.

**Critério de saída:** missão `s10010` exibe cenário/personagens/texturas com iluminação e UI de gameplay; right stick destrava a sequência; sem crash no caminho; fps medido (mesmo que baixo em Debug).

**Riscos:** shaders complexos do Fox Engine exigirem extensões no tradutor → orçar tempo de correção incremental e manter fallback por shader; pressão de memória/streaming → instrumentar alocações e validar com assets reais; EDRAM/resolve incorreto → validar passes isoladamente com dumps.

---

## Subfase 2F — Input real, Release e fechamento da fase

**Objetivo:** consolidar a Fase 2 em um build utilizável e reproduzível, com input real e smoke test visual automatizado, pronto para a Fase 3.

**Tarefas:**
1. **Input real Windows:** implementar backend de gamepad (XInput) + teclado em `XamInputGetState` (e consolidar com `hle/src/input_xam.cpp`), com deadzone/mapeamento/gatilhos; manter `MGS_INPUT_SCRIPT`/`MGS_LIVE_INPUT_FILE` como test harness; testar tradução de estado.
2. **Validar gameplay com input real:** menu de título e right stick em `Seq_Game_FewDaysLater1` usando controle/teclado, sem injeção por script.
3. **Build Release:** retomar `build_rel` com `-j1/-j2` para evitar OOM; validar boot → título → missão; medir tempos de boot, tempo até título e fps; garantir que logs de diagnóstico não degradem performance.
4. **Workarounds:** substituir os patches Lua de calibração de brilho e checagem de DLC por HLE/fluxo real (ou justificar formalmente o que permanecer com issue e plano).
5. **Higiene de diagnóstico:** remover/limitar probes antigos restantes (`ppc_recomp.545/546`, `[DBG Delay]`, `[GPUSTAT]`/`[CANVAS]` verbosos) antes do fechamento; evitar arquivos `.err` gigantes.
6. **Smoke test automatizado:** driver único que sobe o jogo, confirma marcadores de boot/título/missão, verifica frames não vazios (captura) e registra tempos; executável em CI local.
7. **Documentação e commit:** atualizar `PROJECT_STATE.md`, `HLE_STATUS.md`, `CRASH_TRIAGE.md`, `SHADER_LOG.md`, `PLATFORM_LOG.md` (estado real) e registrar dívidas para a Fase 3.

**Entregável:** build Release em Windows com input real, captura e smoke test de boot → título → missão.

**Critério de saída da Fase 2:**
- `mgs5_recomp.exe` (Release) abre janela e apresenta frames reais do jogo.
- Boot → título → menu navegável com input real → `GameStart` → `TppMission.Load` (`s10010`).
- Cutscene e gameplay do prólogo visíveis e controláveis; `Seq_Game_FewDaysLater1` avança com right stick real.
- Sem crash ativo nesse caminho; smoke test visual e documentação atualizados; workarounds temporários removidos ou formalmente justificados.
- Backlog priorizado e riscos da Fase 3 (áudio XMA/XAudio2, performance, conteúdo) registrados.

**Riscos:** Release lento para compilar/OOM → build incremental com paralelismo baixo e monitoramento de memória; input real divergir do script → manter harness e testes de tradução; regressões tardias de render → smoke tests com capturas por marco.

---

## Marcos (milestones)

| Marco | Subfase | Evidência |
|---|---|---|
| **M0** | 2A ✅ | Boot headless até `Seq_Game_FewDaysLater0/1` (commit `d85a458`) |
| **M1** | 2B | Janela do projeto apresenta clear/triângulo + ADR de integração |
| **M2** | 2C | Primeiro frame real do jogo via `VdSwap` + dump PNG |
| **M3** | 2D | Título e menu renderizados e navegáveis |
| **M4** | 2E | Cutscene/prólogo `s10010` em 3D com gameplay destravado |
| **M5** | 2F | Release + input real + smoke test visual + docs/commit de fechamento |

---

## Decisões abertas no início de 2B

1. **Integração:** plugar `rexglue-sdk/src/gpu/xenos` no runtime atual (Opção A) ou migrar o runtime para a base ReXGlue (Opção B)?
2. **Backend primário no Windows:** D3D12 (parece mais direto com `xenos/host/d3d12` + DXC) mantendo Vulkan como alternativa/para ARM64 futura?
3. **Shaders:** tradução em build-time com cache offline por hash de shader, ou sob demanda em runtime com cache em disco? (Provavelmente runtime + cache, para não exigir capturar todos os shaders do jogo antecipadamente.)
4. **Política de captura/fallback:** modo headless deve continuar compilando para regressão rápida e CI sem GPU?
5. **Workarounds de brilho/DLC:** remover já em 2D (dependem de UI/input reais) ou manter até 2F com issue rastreado?

---

## Progresso (2026-12-20)

- **2B concluída com decisão pela Opção B:** ReXGlue SDK v0.11.0 compilado/instalado; projeto `G:\tools\rexglue_mgs5` gerado (`rexglue codegen` exit 0, 1179 arquivos/608,9 MB, ~18 min) e buildado em Debug (~10 min).
- **M1 atingido:** smoke D3D12 nativo (`tools/gpu_smoke`) abriu janela, apresentou 20 frames e validou o readback na RX550; SDK instalado carrega seus módulos.
- **M2 atingido:** `mgs5.exe` do ReXGlue executa swaps reais (~20 fps em Debug, 1280x720) e renderiza telas do jogo via D3D12; com `app.user_root` apontando para o conteúdo `4B4E085E` (junction em `0000000000000000\4B4E085E\00000002` e `B13EBABEBABEBABE\4B4E085E\00000001`), exibe a tela oficial de aviso de save automático com botão OK.
- **Progresso 2C (continuação):** crash intermitente de startup resolvido ao compilar/instalar o SDK também em Debug e religar o `mgs5.exe` Debug (16 runs sem crash); `user_root` formalizado em `G:\tools\rexglue_mgs5\user`; input real (teclado/espaço) validado e test harness `REX_TEST_AUTO_A_*` adicionado no SDK local; corrigidos no SDK local `XamEnumerate` (`REX_ASSERT(flags == 0)` removido) e a referência dangling de `XAMTitle::workspace` no `XamAlloc` (`WorkspaceHeap::Reinitialize` in-place). O jogo já passa dos diálogos iniciais, checagem de conteúdo e loading, exibindo a **tela de abertura/disclaimer** (“This is a work of fiction…”) via D3D12 (`rex_f21_1400.png`). Pendências: avançar abertura/logos até título/menu/missão, build Release, remover instrumentação/test harness temporários do SDK local e versionar/documentar os patches do SDK. Detalhes no ADR 0001 (`docs/adr/0001-renderer-integration.md`).
- **Progresso 2C adicional (continuação):** suporte a controle USB validado (`sdl3,xinput` + `gamecontrollerdb.txt`, log `New controller connected to user 0.`); cena 3D do hospital renderizando corretamente com input real (confirmado pelo usuário). Em Debug o desempenho fica em ~7–12 fps com CPU alta → build Release do projeto iniciado (`build_release.log`). Bug aberto: texturas corrompidas na cutscene inicial (sem warnings de GPU no log; investigar dump de shaders/formatos de textura). Pendências: validar Release até título/menu/missão, corrigir texturas da cutscene inicial, validar right stick, limpar instrumentação/test harness do SDK local e versionar/documentar patches do SDK. Detalhes no ADR 0001 (`docs/adr/0001-renderer-integration.md`).
- **M4 atingido no Release (2C):** auto-Start na tela de título + A levou ao loading, “PROLOGUE: AWAKENING” e à cena interativa do hospital/prólogo com HUD de câmera e glifos de controle (frames 6000–8100 em `capturas\release_menu\`), sem erros. O desfoque nos créditos da abertura parece efeito cinematográfico; investigado e classificado como efeito cinematográfico intencional (créditos sobre hospital desfocado/DOF); sem bug de textura. Pendências 2C/2F: otimizar CPU (5 threads guest saturadas), limpar instrumentação temporária, integrar/depositar o projeto ReXGlue no repo (hoje em `G:\tools\rexglue_mgs5`) e validar right stick/gameplay contínuo.
- **Otimização de codegen tentada e revertida:** flags `*_as_local` + `forward_stack_stores` e `-march=native` compilaram, mas quebraram o boot (leitura guest `0xFFFFFF20` no `Main XThread`); baseline Release restaurado e `-march=native` removido por portabilidade/ARM. Codegen do ReXGlue exigiria bisseção; priorizar cache de shaders (`app.cache_root`), ajustes pontuais de runtime e limpeza/integração do projeto no repo.
- **M3 (tela de título) atingido no Release:** sessão longa com capturas chegou a `METAL GEAR SOLID V: THE PHANTOM PAIN — PRESS START BUTTON` (`frame_05700.png`), passando por logos, créditos/desfoque e despertar no hospital nítido (`frame_04950.png`). Capturas/folhas de contato em `G:\pro\recomp\capturas\release\`. Em execução: teste com auto-Start para menu/missão. A confirmar qual trecho da abertura o usuário considerou “texturas bugadas” (o desfoque dos créditos parece efeito de foco da cena).
- **Release validado (2C):** build Release (`-O3 -DNDEBUG`) concluído e DLLs Release do SDK com os fixes instaladas; execução com auto-A chegou ao logo KONAMI, mas ficou em ~21–24 fps (~5–6 threads de CPU numa i3-10100F), ganho pequeno sobre o Debug. Gargalo aparenta estar na execução/emulação (jogo/command processor/threads Xenos), não só no `-O0`. Teste inicial Vulkan iniciou device/swapchain sem crash; falta medir FPS e investigar hotspots/cache de shaders. Bug de textura da cutscene inicial segue aberto.

- **Cache de shaders/pipelines medido (`app.cache_root`):** sem cache 24.11 fps / cache frio 24.31 / cache quente 24.15 (25 s offscreen, `--gpu.vsync=false`); cache gera ~27 KB (`4B4E085E.xsh` + `.rtv.d3d12.xpso`) e no warm carrega 67 shaders/80 pipelines em 2/11 ms. Não muda FPS sustentado (gargalo nas 5 threads guest), mas evita retrabalho de tradução; habilitado `cache_root = "cache"` no `resources/mgs5.toml`.
- **Esqueleto do projeto ReXGlue integrado ao repo (`rexglue_mgs5/`) e build validado:** CMake, manifesto com caminhos relativos ao repo, fontes, resources, launcher `run_mgs5.ps1` (junctions `user/` + execução com CWD na raiz) e README; `.gitignore` atualizado. Codegen (1179 arquivos, ~16,5 min) e build Release (596 alvos, exit 0, `mgs5.exe` 137 MB) concluídos no repo. Primeiro build expôs uma ordem necessária (codegen → reconfigure para `sources.cmake` → compilar) e o launcher precisou de `Start-Process -Wait` (GUI subsystem); ambos documentados/corrigidos. Sanity pelo launcher no repo: 100 swaps/~24,4 fps (frio) e 200 swaps/~23,8 fps (quente), controle USB reconhecido, cache em `rexglue_mgs5/cache`, sem erros de GPU. Restam: confirmar o trecho das "texturas bugadas", validação de gameplay contínuo/right stick, limpeza da instrumentação temporária do SDK e otimização profunda de CPU.

- **Abertura “desfocada” investigada — não é bug (fecha a dúvida das texturas):** capturas do usuário (`capturas/captura_01..08.png`) e frames Release (`1200–5700`) mostram logos/aviso, montagem vermelha nítida, créditos sobre hospital em bokeh/DOF e despertar com visão turva que vai a foco nítido em `frame_04950.png`; prólogo interativo renderiza correto, sem warnings/erros `gpu`. Classificado como efeito cinematográfico intencional; sem ação de código.

- **2E — right stick e tela de perfil:** right stick para cima (stream `D`, `RY=30000` em 460 s) moveu a câmera para o teto e destravou o avanço até a tela de nome/aniversário do prólogo; o `XamShowKeyboardUI` (prompt de texto do ReXGlue) passou a ser respondido automaticamente via `REX_TEST_AUTO_KEYBOARD_TEXT=Snake`; o branch não resolvido `0x84026B34 -> 0x84026B3C` (codegen) foi corrigido localmente com `goto` para os labels já gerados, sem crash; navegação até `OK` em validação com left stick/A (`F/G/H`) e capturas visíveis 1280×720.

- **2E — tela de perfil concluída e cutscene do prólogo:** preenchendo `Snake` (auto-keyboard) e navegando `baixo → direita → baixo` até `OK` + A, o jogo saiu do perfil e executou a cutscene in-engine (hospital vermelho, “1 week after awakening”, espelho/rosto enfaixado) até a tela **CUSTOMIZE > AVATAR**; capturas em `capturas/release_name4/`, sem erros. Em validação: aceitar avatar (stream I) e entrar no gameplay contínuo.

- **2E — save persistente e avatar:** o save em `capturas`/`user/.../00000001/TPP_SAVE_DATA` passou a ser retomado entre runs; fluxo acelerado título → `CUSTOMIZE > AVATAR`. Mapeada a tela radial (`B` volta de submenu; left stick baixo em ciclo de 12: 9=`Feature`, 10=`OK`, 11=`Re-select`, 12=topo); 10 pulsos + A em validação para concluir o avatar e entrar no gameplay.

- **2E concluído — avatar e prólogo:** após navegar `AVATAR` (9 pulsos baixo → OK; modal `Use this avatar?` com `No` padrão → left → `Yes`), o jogo carregou e entrou no **Prologue: Awakening** (hospital vermelho, cutscene e visão em primeira pessoa no quarto), com save atualizado e sem erros. Capturas em `capturas/release_name12/`.
- **Etapa 3 — teto de 3 núcleos/desempenho:** 720p normal 22,9 fps vs 3 núcleos 14,5 fps; 360p normal 23,7 fps vs 3 núcleos 16,1 fps (CPU ~260–270% com 3 núcleos). Mostra que o Switch exigirá cortes de resolução/passes + otimização de threading/backend, não só compilar ARM64.
- **Etapa 4 — limpeza concluída:** instrumentação temporária removida do SDK (só resta `runtime-fixes.patch`); Release/Debug recompilados/instalados sem `[dbg-swap]`/dump/auto-input; DLLs limpas no projeto; patch temporário apagado do repo; smoke test limpo pelo launcher passou (0 erros, controle conectado). Pendências futuras: corrigir o branch de codegen no gerador e regenerar, validar gameplay contínuo com input físico, otimização/port ARM64-Switch.

- **Codegen fix no gerador validado:** `FunctionGraph::GetFunctionContaining` corrigido (blocos out-of-line com funções intermediárias), patch `rexglue-mgs5-codegen-fix.patch` + teste de regressão; `rexglue codegen --ignore-stamp` (1005 s) regenerou com `0 written / 1176 unchanged` e **sem** avisos de branch não resolvido; build Release ok.
- **Gameplay contínuo validado:** save → CONTINUE → loading → prólogo jogável (Snake rastejando, HUD MAP/MOVE, câmera/movimento/crawl até a porta) no build limpo/regenerado, sem erros; capturas em `capturas/release_gameplay/`. Harness temporário reaplicado só para o teste e removido de novo; SDK/DLLs finais contêm apenas runtime-fixes + codegen-fix.

- **Benchmark PresentMon (clean Release) e auditoria ARM64/Switch:** baseline 23,7–23,8 fps (CPU ~544–564%); cap 20 fps = 18,7 fps/CPU 516% (pouco alívio de CPU); 3 núcleos = 16,6–17,4 fps/CPU ~267–269%; prioridades/afinidades/async sem ganho relevante (async off+pipeline threads=1 ~+3,5% marginal). Ambiente ARM64 parcial: devkitA64 GCC16.1+libnx (sem deko3d), Android NDK 27/28 (Clang 19 < 20; falta `rex/main_android.h`), Docker linux/arm64 QEMU ok, Windows ARM64 sem CRT MSVC. Port Switch/Android continua bloqueado por toolchain/suporte de plataforma; build Debug limpo do projeto em validação.

- **Build Debug limpo validado:** build Debug (594 alvos, exit 0, `Debug/mgs5.exe` 175 MB) e smoke de 15 s via launcher (vivo, CPU ~420%, 0 erros, 580 mappings, controle conectado); DLLs Debug limpas verificadas.

- **Controles testados:** `ui.video_mode_width/height` separa resolução interna (min 640×480; testados 854×480/960×540) da janela 1280×720 com upscale, sem mudar FPS/CPU no host (útil para GPU/banda no Switch); máscaras de CPU: 0xff 23,4 fps, 4 físicos 17,7, 3 físicos 16,5, 2 físicos+SMT 17,1 — SMT ajuda e sem ganho de pinning; usar 0x15 como simulação otimista de 3 núcleos do Switch.

- **Spike Linux ARM64 (Docker/QEMU):** configure `linux-arm64` ok (Clang 21 + GCC 13, Vulkan ON); `librexbase.so`/`librexppc.so`/`librexkernel.so`/`librexapp.so` ELF AArch64 gerados; build completo inviável sob QEMU (>70 min) — ver `docs/ARM64_BRINGUP.md`.

- **Otimização de host (Fase 3, 2026-12-21):** perfil de threads identificou `WriteKernelTime`→`GetThreadTimes` (~17% em `NtQueryInformationThread`) e `MaybeYield`→`SwitchToThread`; throttle de `WriteKernelTime` a 1 ms mantido em `patches/rexglue-mgs5-runtime-perf.patch` (híbrido de yield revertido). Gargalo de FPS é GPU (~98–100% no engine 3D; trabalho quase fixo por frame, não pixels). `gpu.xenos.execute_unclipped_draw_vs_on_cpu = true` em `resources/mgs5.toml` (estimativa de `max_y` no CPU encolhe RT/EDRAM) levou o boot/loading de 23,6–23,7 → 37,0–37,2 fps e o prólogo jogável de 19,05 → 27,30 fps (+43%; CPU 592% → 541%). Config validada em Release/Debug limpos; instrumentação temporária reaplicada só para o teste de gameplay e removida.

## Primeiros passos (semana 1 de 2B)

1. Inspecionar `G:\tools\rexglue-sdk\src\gpu\xenos` e `G:\tools\rexglue-sdk\out\build\win-amd64`; mapear API de entrada (memória física, ring, callbacks, present) e dependências.
2. Compilar a biblioteca/host de GPU do `rexglue-sdk` local e validar os shaders pré-compilados.
3. Prototipar janela + device + clear/present (spike M1) fora do jogo, depois acoplado ao executável.
4. Escrever ADR em `docs/` escolhendo Opção A ou B com estimativa refinada para 2C–2E.
5. Preparar harness de captura de framebuffer (PNG/PPM) e contadores de swap/frame.
