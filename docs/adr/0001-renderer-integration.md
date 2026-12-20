# ADR 0001 — Estratégia de integração do renderer Xenos (Fase 2B)

- **Status:** Aceito — **Opção B (projeto/runtime ReXGlue como caminho principal)**
- **Data:** 2026-12-20
- **Contexto:** Fase 2 (bring-up visual), subfases 2B/2C

## Contexto

O runtime atual (`src/main.cpp` + `src/hle_stubs.cpp`, x86-64 Windows, MSVC C++17) executa o jogo headless até o título e a missão `s10010` (`d85a458`). O seam de GPU atual é apenas um handshake: consome o ring PM4, atende waits/eventos/scratch/interrupções/vblank e trata `VdSwap`/`XE_SWAP` como contador. Nenhum draw, shader, textura ou present real é executado.

O objetivo da Fase 2 é chegar a vídeo real do jogo (título/menu e missão). Há uma pilha completa local em `G:\tools\rexglue-sdk` (ReXGlue SDK v0.11.0):

- `src/gpu/xenos` — command processor PM4, register file, shared memory, pipeline de shaders (uCode → DXBC/DXIL e SPIR-V), caches de textura/render target/pipeline.
- `src/gpu/xenos/host/d3d12` e `host/vulkan` — drivers de apresentação e providers.
- Runtime completo (kernel/XAM/FS/UI/input/áudio), codegen próprio (`rexglue codegen`) e `TitleApp` com present thread, overlays e seleção de drivers.

## Opções consideradas

### Opção A — Plugar a GPU do ReXGlue no runtime atual
- Manter o runtime/HLE atual e o código gerado por XenonRecomp (`generated/mgs5`).
- Integrar `XenosGraphicsDriverBase`/command processor do ReXGlue via carga de módulo (`rexgpu-xenos-d3d12.dll`), adaptando memória física guest, interrupções/vblank, ring/registradores MMIO, `Vd*`, janela/present loop e a ponte C++17/MSVC atual ↔ SDK compilado em Clang 23/C++23.
- Prós: preserva o boot já validado e evita recompilar 186k funções.
- Contras: bastante código de cola e risco de atrito de ABI/estruturas de contexto; runtime separado do SDK.

### Opção B — Migrar o runtime para a base do ReXGlue SDK
- Usar `rexglue init` + `rexglue codegen` para gerar o código do `Default.xex` na ABI do ReXGlue e construir um projeto `TitleApp` com runtime/HLE/GPU/input/UI/áudio do SDK.
- Prós: renderer, present thread, shader cache, input/UI e caminhos multiplataforma já integrados; menos código proprietário de cola.
- Contras: recompilar ~186k funções (tempo/memória de build); validar se o HLE/codegen do ReXGlue cobre o boot de MGS5 sem regressões; peculiaridades do título podem exigir correções no SDK.

## Decisão

**Adotar a Opção B** como caminho principal da Fase 2+: usar um projeto ReXGlue para o MGS5 e evoluir runtime/HLE/renderer a partir dele. O runtime custom atual (`src/hle_stubs.cpp`) permanece como referência de comportamento e fallback de comparação (marcadores de boot, fluxo Lua, checagens de conteúdo), sem investir na integração da Opção A.

## Evidências do spike 2B/M2 (2026-12-20)

### Ambiente e build
- Vulkan SDK 1.4.370.0 capturado manualmente em `G:\VulkanSDK\1.4.370.0` (instalador exigia elevação de admin). Foi necessário backportar em `vulkan_beta.h` as definições de `VK_KHR_portability_subset` (`VkPhysicalDevicePortabilitySubsetFeaturesKHR` e `VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PORTABILITY_SUBSET_FEATURES_KHR`), removidas nos headers 1.4.370 mas referenciadas pelo ReXGlue v0.11.
- Submódulos `excrypt`, `tomlplusplus`, `tracy` e `tlsf` estavam vazios; populados manualmente nos commits registrados.
- ReXGlue SDK v0.11.0 compilado com Clang 23.1.5 e Ninja Multi-Config (Release), `REXGLUE_BUILD_TESTS=OFF`, `REXGLUE_ENABLE_TRACY=OFF`; instalado em `G:\tools\rexglue-sdk\out\install\win-amd64`.
- **M1 concluído:** smoke `tools/gpu_smoke` (D3D12 + DXIL via DXC) abriu janela 1280x720 na Radeon RX550, apresentou 20 frames e gerou `m1.ppm`; pixels centrais/fundo conferem com a interpolação/clear esperados. O SDK instalado também carrega seus módulos (`rexui`, `rexgpu`, `rexkernel`, etc.) com sucesso.

### Projeto ReXGlue MGS5
- Projeto criado em `G:\tools\rexglue_mgs5` com `rexglue init` a partir do `Default.xex` (game root: pasta interna `Metal Gear Solid V The Phantom Pain`).
- `rexglue codegen` concluiu com **exit 0** em **1087,8 s (~18 min)**, gerando **1179 arquivos / 608,9 MB** em `generated/default`:
  - avisos não fatais: função `0x836DD200` com 1.899.873 bytes excedendo `max_file_size_bytes` (1 MiB); branches condicionais não resolvidos `0x84026B28 -> 0x84026B38` e `0x84026B34 -> 0x84026B3C`.
- Build Debug do projeto (`mgs5.exe`, 594 alvos com PCH) concluiu em **~10 min** (Clang 23, ~15,7 MB de log com warnings de vetorização do simde), gerando executável de 175 MB e copiando as DLLs do SDK.

### Execução e vídeo real (M2 atingido)
- `mgs5.exe` com `--gpu.driver=d3d12` abriu janela SDL3 fullscreen, criou device/features D3D12 na RX550, traduziu shaders uCode e criou pipelines reais (`Creating graphics pipeline with VS…, PS…`).
- O driver Xenos executa swaps reais: **600 swaps em ~30 s (~20 fps em Debug)**, front buffers 1280x720 alternando entre `0x1E410000` e `0x1E7A8000`.
- Captura direta do backbuffer D3D12 (dump PPM temporário via presenter, `REX_DUMP_FRAME`/`REX_DUMP_PATH`) confirmou imagem renderizada pelo jogo:
  - com `app.user_root` padrão (pasta `user` do executável), o jogo exibe a mensagem **“Game disc has not been installed / To play METAL GEAR SOLID V: THE PHANTOM PAIN, insert disc 1 to install and install the game data.”**;
  - criando `app.user_root` com a árvore de conteúdo esperada pelo ReXGlue (`<XUID>/<TitleID>/<ContentType>/`): junction `0000000000000000\4B4E085E\00000002 -> ...\game\Metal Gear Solid V The Phantom Pain\4B4E085E\00000002` e `B13EBABEBABEBABE\4B4E085E\00000001 -> ...\4B4E085E\00000001` (arquivos STFS/LIVE/PIRS instalados), o jogo passa da checagem e renderiza a **tela oficial de aviso de save automático** (“This game has an automatic save. A notification will appear on screen when the game is starting. Do not turn the system off during this time.”) com botão **OK**.
- Isso valida ponta a ponta: runtime ReXGlue + codegen MGS5 + command processor Xenos + tradução de shaders + pipeline D3D12 + apresentação real de UI do jogo.

### Problemas conhecidos / dívidas abertas para 2C
1. **Crash esporádico de startup no host:** em algumas execuções o `mgs5.exe` (Debug) cai imediatamente após inicializar o device D3D12 com `ACCESS_VIOLATION` em `std::_Container_base12::_Orphan_all` (`mgs5.exe+0x002721dc`, stack com `MSVCP140D.dll`), antes de mapear a memória guest. Ocorreu de forma intermitente (~2 de ~8 execuções); investigar mistura de STL Debug/Release (projeto Debug linkando bibliotecas Release do SDK instalado) ou bug no startup/HLE do SDK.
2. **Caminho de conteúdo:** hoje o `user_root` com junctions é um workaround de teste; definir no projeto/SDK o mapeamento limpo de `4B4E085E/00000002` (conteúdo instalado) e `00000001` (saves), sem depender de junction manual.
3. **Input:** `PostMessage` de Space/Return numa janela em segundo plano não fechou o diálogo OK; validar input real (teclado/gamepad, foco da janela ou `hid.mnk_mode`) para prosseguir além da tela inicial.
4. **Instrumentação local temporária:** o SDK local em `G:\tools\rexglue-sdk` recebeu logs `[dbg-swap]` em `command_processor.cpp` e dump de frames em `d3d12_presenter.cpp` (`REX_DUMP_FRAME`/`REX_DUMP_PATH`). São ferramentas de diagnóstico locais (não versionadas no repo do jogo) e devem ser removidas ou formalizadas antes do fechamento da fase.
5. **Build Release e desempenho:** o build Debug levou ~10 min e roda a ~20 fps; avaliar build Release do projeto, tempo de compilação e desempenho.

## Progresso 2C (continuação — 2026-12-20)

- **Crash intermitente de startup resolvido (causa provável confirmada):** o `mgs5.exe` Debug estava linkando as DLLs/libs **Release** do SDK (STL Debug × Release). O SDK também foi compilado/instalado em Debug (`rexglueTargets-debug.cmake`, `*d.dll`), o projeto foi reconfigurado/religado contra as libs Debug e o crash de startup não reproduziu mais (16 execuções curtas consecutivas sem crash).
- **Mapeamento de conteúdo formalizado no projeto:** criado `G:\tools\rexglue_mgs5\user` com junctions `0000000000000000\4B4E085E\00000002 -> ...\4B4E085E\00000002` e `B13EBABEBABEBABE\4B4E085E\00000001 -> ...\4B4E085E\00000001`; execução usa `--app.user_root=G:\tools\rexglue_mgs5\user`.
- **Input real validado:** focando a janela brevemente e enviando Espaço (A) via teclado, o diálogo OK é fechado e o jogo avança de tela (confirmado em capturas). Para automação determinística sem roubar foco do desktop, foi adicionado no SDK local um test harness `REX_TEST_AUTO_A_START_MS/PERIOD_MS/HOLD_MS/COUNT` em `xam_input.cpp` que injeta o botão A do gamepad no `XamInputGetState` (equivalente ao `MGS_INPUT_SCRIPT` do runtime custom; remover/formalizar antes do fechamento da fase).
- **Correções aplicadas no SDK local (Debug, fora do repo do jogo por enquanto):**
  1. `src/xam/xam_enum.cpp`: `XamEnumerate` ignorava `flags` não-zero mas tinha `REX_ASSERT(flags == 0)`, que abortava o MGS5 durante “Checking installed game data”; assert removido (flags tratado como ignorado).
  2. `src/kernel/{workspace_heap.cpp,process.cpp}` + `include/rex/kernel/guest_allocator.h`: `TitleState::CreateWorkspace` substituía o `WorkspaceHeap` (384 KB inicial → tamanho real do XEX), liberando o objeto ainda referenciado por `XAMTitle::workspace`; o `XamAlloc` do MGS5 no loading chamava `Allocate` no objeto morto (`0xcdcd...`). Adicionado `WorkspaceHeap::Reinitialize(size)` para trocar a faixa in-place preservando o objeto/referência.
- **Resultado do boot com renderer real (run `run21`, auto-A):** diálogo de save automático → checagem de dados instalados → aviso Xbox Live offline → aviso de conteúdo “GROUND ZEROES” → tela de loading com spinner → **tela de abertura do jogo** (“This is a work of fiction. Details of actual persons, organizations, events, etc. featured within include fictitious elements.”), renderizada via D3D12 (~20 fps em Debug, janela 640×360/624×321). Capturas em `C:\Users\eriks\AppData\Local\Temp\opencode\rex_f21_*.png` (ex.: `rex_f21_1400.png`).
- **Controle USB real validado:** com o controle conectado via USB, o Windows/XInput passa a reportar slot 0 (`Controlador XBOX 360 para Windows`, `caps_res=0`), o SDL3 reporta `XInput Controller #1` como gamepad e o log do ReXGlue registra `New controller connected to user 0.`. Configuração do projeto (`mgs5.toml` + `resources/gamecontrollerdb.txt`): `hid.drivers = "sdl3,xinput"`, 580 mapeamentos carregados, `title.game_root`/`app.user_root` persistidos; cópia automática dos recursos adicionada ao `CMakeLists.txt`.
- **Cena 3D do hospital confirmada pelo usuário:** após a abertura/créditos, a primeira cena onde o protagonista acorda no hospital renderiza corretamente com o renderer real (input real do controle USB funcionando). Em Debug o swap rate cai para ~7–12 fps nas cenas mais pesadas com alto uso de CPU, como esperado para código gerado sem otimização.
- **Novo bug visual em investigação:** a cutscene inicial (antes do hospital) apresenta texturas corrompidas. Não há warnings/erros `gpu` no log do ReXGlue (apenas ruído de `NtQueryInformationFile(XFileXctdCompressionInformation)` e `XMsgStartIORequestEx`), indicando tradução incorreta silenciosa específica daquela cena. Capturas do trecho estão em `G:\pro\recomp\capturas\`; investigar com dump de shaders (`gpu.xenos.dump_shaders`), formatos de textura/render target e reprodução controlada.
- **Build Release concluído e medido:** `cmake --build out/build/win-amd64 --config Release --target mgs5 -j2` terminou com exit 0 (596 alvos; `mgs5.exe` 137 MB com `-O3 -DNDEBUG`, confirmado na linha de compilação); `rexkernel.dll` e `rexxam.dll` Release foram recompilados com os fixes (`WorkspaceHeap::Reinitialize`, `XamEnumerate`, auto-A de teste) e copiados para a pasta Release.
- **Desempenho no Release:** a execução de validação com auto-A passou dos diálogos/loading e chegou ao logo **KONAMI** (capturas `rex_rel_1200.png`), mas a taxa de swaps ficou em **~21,4 fps** (default) e **~24,1 fps** com `--gpu.vsync=false`, com **~500–590% de CPU** (5–6 threads ocupadas numa Intel i3-10100F, 4c/8t). O ganho sobre o Debug foi pequeno, indicando que o gargalo principal não é apenas a otimização do código gerado, e sim custo de execução/emulação do jogo e/ou do command processor/threads do Xenos.
- **Perfil por thread (Release, durante boot/carregamento):** 5 threads guest (`Main XThread` + 4 `XThread*`) a ~93–98% de CPU cada; `GPU Commands` ~18%; um thread de apoio ~46%; total ~550% (i3-10100F 4c/8t). O gargalo é o código recompilado rodando em múltiplas threads, não o renderer. Opções futuras de otimização: flags de codegen do ReXGlue (`skip_lr`, `ctr_as_local`, `non_volatile_as_local` etc.), `-march=native` no build do projeto, e cache de shaders/pipelines (`app.cache_root`).
- **Patches preservados:** `patches/rexglue-mgs5-runtime-fixes.patch` (fixes a manter) e `patches/rexglue-mgs5-debug-instrumentation.patch` (temporário, remover na limpeza) + `patches/README.md`, commit `7af4496`.
- **Marco M3 (tela de título) atingido no Release:** sessão longa com auto-A capturou 30 frames (1200–5700) em `C:\Users\eriks\AppData\Local\Temp\opencode\capturas_release\` (cópias em `G:\pro\recomp\capturas\release\`): logos KONAMI/Kojima, citação, sequência estilizada vermelha, créditos sobre cena desfocada, despertar no hospital (nurse nítida em `frame_04950.png`) e a tela **“METAL GEAR SOLID V: THE PHANTOM PAIN — PRESS START BUTTON”** em `frame_05700.png`. A abertura tem forte desfoque/DOF aparentemente intencional antes do foco no hospital; ainda confirmar com o usuário qual trecho exato apresentou “texturas bugadas”.
- **Harness de input ampliado:** `xam_input.cpp` agora aceita até três streams independentes (`REX_TEST_AUTO_A/B/C_*`, com `MASK` hex); execução Release em andamento com Start (`0x0010`) na tela de título e A para navegar até menu/missão. Patch de instrumentação atualizado em `patches/rexglue-mgs5-debug-instrumentation.patch`.
- **M4 atingido no Release — prólogo/missão renderizados e interativos:** execução com auto-Start (`0x0010` em 360 s) + A fechou o título, mostrou loading spinner, “PROLOGUE: AWAKENING” e a cena do hospital com médico/enfermeira e HUD “Move camera”/glifos do controle. Frames 6000–8100 em `C:\Users\eriks\AppData\Local\Temp\opencode\capturas_release_menu\` (cópias em `G:\pro\recomp\capturas\release_menu\`); nenhum erro/crash no log. A cena do hospital/prólogo renderiza nítida e correta.
- **Sobre o “textura bugada” da abertura:** os frames 1200–5700 mostram uma sequência estilizada vermelha e créditos sobre cena fortemente desfocada que vai a foco no hospital (`frame_04950.png`), compatível com efeito cinematográfico/DOF; como o prólogo renderiza correto depois, registrar como “a confirmar com o usuário o trecho exato”, sem ação de código por enquanto.
- **Experimento de otimização de codegen (revertido):** flags `ctr/xer/reserved/cr/non_argument/non_volatile_as_local` + `forward_stack_stores` e `-march=native` compilaram (exit 0), mas quebraram o boot: `ACCESS_VIOLATION` no `Main XThread` lendo guest address `0xFFFFFF20` no início da execução. Manifesto/CMakeLists e binário Release baseline foram restaurados (`.baseline` + `baseline_release_bin`; sanity run sem crash, swaps normais). `-march=native` foi removido também por portabilidade (alvo final ARM; só faria sentido como benchmark local). O `generated/default` local está com o código otimizado até o próximo codegen com o manifesto baseline.
- **Otimizações de codegen do ReXGlue não são plug-and-play no MGS5:** exigiriam bisseção flag-a-flag (cada rodada ~18 min codegen + ~18 min build) e correções de codegen; não é o caminho mais barato agora. Alternativas: cache de shaders/pipelines (`app.cache_root`), otimizações pontuais no runtime/command processor e, se necessário, perfilamento mais profundo dos 5 threads guest.
- **Teste rápido Vulkan:** `--gpu.driver=vulkan` iniciou instância/device/swapchain (640×360) na RX550 sem crash, mas ainda sem medição de FPS (o backend Vulkan não tem o log `[dbg-swap]` nem dump de frames que adicionei só no D3D12); há logs de frames pulados por pipelines assíncronos em placeholder.
- **Ainda em aberto:** acompanhar o restante da abertura/logos até o título/menu e missão com o build Release; investigar/corrigir as texturas da cutscene inicial; validar input real de forma estável (gamepad/teclado) e depois o right stick da missão; remover a instrumentação/test harness temporários do SDK local e documentar/versionar os patches necessários do SDK.

## Consequências / próximos passos (2C)
- Corrigir/entender o crash intermitente de startup (prioridade máxima antes de validar fluxos longos).
- Formalizar o mapeamento de conteúdo instalado (ou documentar/configurar `app.user_root` no projeto) e remover o junction manual.
- Validar input real (teclado/gamepad) para pressionar OK e observar o próximo estágio do boot (logo/abertura/título) com capturas de frames.
- Instrumentar/observar o progresso do jogo no runtime ReXGlue (logs de ações/sequências ou hooks) para confirmar boot → título → missão com renderer real.
- Ao final da fase: remover instrumentação temporária do SDK local, atualizar docs (`PROJECT_STATE`, `HLE_STATUS`, `CRASH_TRIAGE`, `SHADER_LOG`) e versionar/documentar os patches necessários do SDK/scripts de build.
