# MGS5 Recomp — projeto ReXGlue (Windows x86-64)

Projeto de bring-up da Fase 2 usando o **ReXGlue SDK v0.11.0** (XenonRecomp/ReXGlue) para
recompilar e executar *Metal Gear Solid V: The Phantom Pain* (Xbox 360, TU11) nativamente
no host x86-64, com GPU Xenos emulada e Vulkan como backend padrão (D3D12 também disponível).

> **Clean-room:** nenhum arquivo proprietário do jogo (XEX, assets, conteúdo instalado,
> capturas) é versionado aqui. `game/`, `generated/`, `out/`, `user/`, `cache/` e `capturas/`
> são ignorados pelo git. É necessário ter o dump do jogo localmente em `../game/`.

## O que já funciona (Release)

- Boot -> diálogos de sistema -> loading -> abertura/créditos -> **tela de título** (`PRESS START`).
- Título -> menu -> início do prólogo: configuração de perfil (nome via `XamShowKeyboardUI`,
  aniversário), customização de avatar (`CUSTOMIZE > AVATAR`, confirmação `Use this avatar?`),
  cutscene e **Prologue: Awakening jogável** (Snake rastejando no hospital, HUD MAP/MOVE, câmera
  e movimentação até a porta; save → CONTINUE retoma o prólogo).
- Save persistente via `user/` (`TPP_SAVE_DATA`, `TPP_CONFIG_DATA`, `PERSONAL_DATA`).
- Right stick/câmera, navegação de perfil/avatar e inputs de menu validados com o harness
  temporário (removido do SDK na limpeza; ver `../patches/README.md`).
- Controle USB/XInput reconhecido (`sdl3,xinput` + `gamecontrollerdb.txt`, 580 mappings).

## Requisitos

- Windows x86-64, Clang 23 (target MSVC), Ninja, CMake >= 3.25.
- **ReXGlue SDK v0.11.0** compilado e instalado nos configs **Release e Debug** em
  `G:/tools/rexglue-sdk/out/install/win-amd64` (ou ajuste `CMAKE_PREFIX_PATH` em
  `CMakePresets.json` / passe `-DREXSDK_DIR=...`).
- Vulkan SDK em `VULKAN_SDK` (usado ao configurar/compilar; ver observação sobre headers
  1.4.370 em `../patches/README.md`).
- Aplicar o patch de fixes locais do SDK antes de compilar:
  `git -C <rexglue-sdk> apply ../patches/rexglue-mgs5-runtime-fixes.patch`.
- Dados do jogo em `../game/Metal Gear Solid V The Phantom Pain/...` (pasta com
  `Default.xex`) e conteúdo instalado em `../game/Metal Gear Solid V The Phantom Pain/4B4E085E/`.
- Controle opcional: USB/XInput (testado com controle Xbox 360); teclado também funciona
  (`hid.mnk_mode=true` mapeia Espaço/Enter etc., veja `docs/reference/cvars.md` do SDK).

## Build

```powershell
# na pasta deste projeto; Clang/Ninja no PATH e VULKAN_SDK definido para o SDK
cmake --preset win-amd64

# Primeira vez (quando generated/default/sources.cmake ainda não existe):
# 1) rode só o codegen (~16 min; gera 1179 arquivos em generated/default)
cmake --build out/build/win-amd64 --config Release --target mgs5_codegen -j 2
# 2) reconfigure para o CMake enxergar generated/default/sources.cmake (target mgs5_recompiled)
cmake --preset win-amd64
# 3) compile Release (recomendado)
cmake --build out/build/win-amd64 --config Release --target mgs5 -j 2

# Builds seguintes (manifesto inalterado): só recompila o que mudou
cmake --build out/build/win-amd64 --config Release --target mgs5 -j 2
# Debug (opcional; requer SDK Debug instalado)
cmake --build out/build/win-amd64 --config Debug --target mgs5 -j 2
```

> **Ordem no primeiro build:** `rexglue_project` inclui `generated/default/sources.cmake`
> apenas se ele existir no configure. Se você rodar `cmake --build --target mgs5` direto num
> checkout sem `generated/`, o codegen roda mas o link falha (`kPPCImageConfig` indefinido)
> porque as fontes geradas não entraram no target. Nesse caso basta rodar o passo 2
> (`cmake --preset win-amd64`) e compilar de novo; o codegen não é repetido.

O `rexglue codegen` roda automaticamente pelo build quando o manifesto/hooks mudam
(~18 min para o MGS5; depois reconfigura via `CMAKE_CONFIGURE_DEPENDS` quando a lista de
fontes muda); depois compila os 1179 arquivos gerados. O executável fica em
`out/build/win-amd64/<Config>/mgs5.exe` junto com as DLLs do SDK e os resources copiados
(`mgs5.toml`, `gamecontrollerdb.txt`).

> **Codegen:** o patch `../patches/rexglue-mgs5-codegen-fix.patch` corrige no gerador o bug que
> deixava dois branches condicionais internos de `sub_840269A0` (`0x84026B28 -> 0x84026B38`,
> `0x84026B34 -> 0x84026B3C`) como `REXCPU_FATAL` (com teste de regressão). Com ele aplicado, o
> codegen regenera sem avisos de branch não resolvido. Ver `../docs/CRASH_TRIAGE.md` item 10.

## Executar

```powershell
.\run_mgs5.ps1                 # Release, tela cheia (padrão)
.\run_mgs5.ps1 -Windowed       # janela 1280x720
.\run_mgs5.ps1 -Config Debug   # build Debug
.\run_mgs5.ps1 -SetupOnly      # só prepara user/ (junctions) e não inicia
```

O launcher:
1. cria os junctions de conteúdo em `user/` (`0000000000000000\4B4E085E\00000002` e
   `B13EBABEBABEBABE\4B4E085E\00000001` apontando para `../game/.../4B4E085E/...`);
2. executa o `mgs5.exe` com diretório atual na raiz do projeto (para `user_root = "user"`,
   `game_root = "../game/..."` e `cache_root = "cache"` resolverem).

Alternativamente, para executar manualmente, use o diretório atual na raiz do projeto e
copie `resources/mgs5.toml` e `resources/gamecontrollerdb.txt` ao lado do executável.

O backend host é selecionado por `[gpu] driver` em `resources/mgs5.toml`: `vulkan` ou `d3d12`.
O D3D12 também pode ser selecionado na linha de comando com `--gpu.driver=d3d12`. O cache
`cache_root = "cache"` guarda shaders/pipelines por backend em `cache/shaders/shareable/`; aquece
o arranque, mas não aumenta o FPS sustentado.

O mesmo `resources/mgs5.toml` ativa por padrão `[gpu.xenos] execute_unclipped_draw_vs_on_cpu = true`:
em draws sem clip com scissor/altura gigantes, o VS roda no CPU para estimar o `max_y` real e
encolher a altura usada do render target/EDRAM (menos clears/resolves). Medido com PresentMon
no backend D3D12 (1280×720, vsync off, i3-10100F + RX550, Release): boot/loading **23,6–23,7 → 37,0–37,2 fps** e
prólogo jogável **19,05 → 27,30 fps** (+43%; CPU 592% → 541%). Sem a opção (para comparar/validar):
`--gpu.xenos.execute_unclipped_draw_vs_on_cpu=false` (a CLI tem precedência sobre o arquivo).

Opcional/experimental (Vulkan): `--gpu.resolution_downscale=2` reduz pela metade a resolução
interna dos render targets host (resolves/texturas seguem em resolução de guest). Medido:
boot/loading ~41,4 → ~73 fps (+76%), prólogo ~28,1 → ~44,5 fps (+58%); porém a cena 3D do gameplay
apresenta artefato visual em blocos (UI correta), então o padrão é 1 (resolução nativa no PC).

## Instrumentação (removida)

O harness temporário de diagnóstico (`REX_TEST_AUTO_*`, `REX_TEST_AUTO_KEYBOARD_TEXT`,
`REX_DUMP_FRAME`, `[dbg-swap]`) foi removido do SDK na limpeza da Fase 2 (foi reaplicado apenas
durante a validação final de gameplay e removido em seguida). O SDK local contém apenas
`../patches/rexglue-mgs5-runtime-fixes.patch`, `../patches/rexglue-mgs5-codegen-fix.patch` e
`../patches/rexglue-mgs5-runtime-perf.patch`; o harness antigo fica no histórico do git
(commits até `f824acc`).

## Estado e limitações conhecidas

- Ver `../docs/PROJECT_STATE.md`, `../docs/PHASE2_PLAN.md`, `../docs/CRASH_TRIAGE.md` e
  `../docs/adr/0001-renderer-integration.md`.
- Desempenho (i3-10100F + RX550): com a config padrão (vscpu) + patches Vulkan, **~44,6 fps no
  boot/loading** e **~29,4 fps no prólogo** a 1280×720 (baseline Vulkan anterior 41,4 / 28,1;
  D3D12 ~37/27,3). Sem `execute_unclipped_draw_vs_on_cpu`, ~23,7/19 fps.
  Com afinidade em **3 núcleos** (simulando o orçamento de CPU do Switch), o baseline cai para
  ~14–16 fps; flags de codegen (`*_as_local`) quebraram o boot e foram revertidas; `-march=native`
  não é usado (alvo final ARM64).
- O desfoque forte nos créditos da abertura é efeito cinematográfico/DOF intencional.
- Alvo secundário Switch (ARM64/deko3d) ainda não tem backend no SDK v0.11; exige port de
  plataforma/renderer e controles de resolução <1x/qualidade/threads (ver ADR).
- Cross-compile Linux ARM64 (Fase 3): SDK completo e `mgs5` Linux ARM64 (PIE 134,9 MB)
  gerados; scripts em `../docs/arm64-cross/` e resultados/smoke em `../docs/ARM64_BRINGUP.md`.
