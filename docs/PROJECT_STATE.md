# MGS5 Recomp - Project State

## Caminho atual (Fase 2 — ReXGlue)

- **Runtime principal:** projeto `rexglue_mgs5/` (ReXGlue SDK v0.11.0 + renderer Xenos → D3D12)
  em `G:\pro\recomp\rexglue_mgs5`; fontes/CMake/manifesto/resources/launcher versionados no repo.
- **Fluxo verificado no Release (2026-12-20):** boot → diálogos iniciais → logos/créditos/abertura →
  tela de título (`PRESS START BUTTON`) → Start/A → loading → **Prologue: Awakening** (cena 3D do
  hospital com HUD "Move camera" e glifos de controle), renderizando nítida e sem erros no log.
  Capturas fora do git em `capturas/release/` e `capturas/release_menu/`.
- **Input:** controle USB/XInput validado no host (`sdl3,xinput`, 580 mappings); falta validar
  right stick/gameplay contínuo. Automação de bring-up usa harness temporário no SDK local.
- **Desempenho:** ~21,4 fps (vsync) / ~24,1 fps (vsync off) no Release (i3-10100F, 4c/8t);
  5 threads guest saturadas (~500-600% CPU). `app.cache_root` habilitado (sem ganho de FPS
  sustentado; evita retradução). Flags de otimização de codegen (`*_as_local` etc.) quebraram
  o boot e foram revertidas; ver `docs/adr/0001-renderer-integration.md`.
- **Fixes do SDK (patch a manter):** `patches/rexglue-mgs5-runtime-fixes.patch`
  (`WorkspaceHeap::Reinitialize`, `XamEnumerate`). Instrumentação temporária em
  `patches/rexglue-mgs5-debug-instrumentation.patch` (remover na limpeza).
- **Abertura/“texturas bugadas”:** investigado — os créditos sobre hospital desfocado e o despertar com visão turva são efeito cinematográfico/DOF intencional (capturas do usuário e frames Release); o hospital/prólogo renderiza nítido e sem erros de GPU. Não é bug de textura.
- **Perfil/prólogo (2E):** right stick validado (moveu câmera), `XamShowKeyboardUI` respondido via harness (`Snake`), tela de nome/aniversário concluída (left stick baixo/direita + A) e cutscene in-engine do prólogo executada até **CUSTOMIZE > AVATAR**; sem crashes/erros após patch local do branch de codegen `0x84026B34 -> 0x84026B3C`. Em validação: avatar e gameplay contínuo.
- **Aberto:** entrar no gameplay contínuo/validar input real; otimização profunda de CPU; limpeza da instrumentação temporária; corrigir no gerador o branch de codegen e regenerar.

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
