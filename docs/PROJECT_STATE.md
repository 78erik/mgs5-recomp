# MGS5 Recomp - Project State

## Caminho atual (Fase 2 — ReXGlue)

- **Runtime principal:** projeto `rexglue_mgs5/` (ReXGlue SDK v0.11.0 + renderer Xenos → D3D12)
  em `G:\pro\recomp\rexglue_mgs5`; fontes/CMake/manifesto/resources/launcher versionados no repo.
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
- **Desempenho:** ~21–24 fps no Release (i3-10100F + RX550, 1280×720/640×360; GPU ~98% a 720p;
  5 threads guest saturadas, ~500–600% CPU). Com afinidade em **3 núcleos**, cai para **14,5–16,1 fps**
  (~260–270% CPU). `app.cache_root` habilitado (sem ganho de FPS sustentado). Flags de codegen
  (`*_as_local`) quebraram o boot e foram revertidas; `-march=native` descartado (alvo ARM64).
- **Fixes do SDK:** apenas `patches/rexglue-mgs5-runtime-fixes.patch` (`WorkspaceHeap::Reinitialize`,
  `XamEnumerate`). A instrumentação temporária foi **removida** do SDK e as DLLs Release/Debug foram
  recompiladas/instaladas sem ela; smoke test limpo passou pelo `run_mgs5.ps1`.
- **Codegen:** bug dos branches internos de `sub_840269A0` corrigido no gerador (`GetFunctionContaining`
  percorre candidatos anteriores; patch `patches/rexglue-mgs5-codegen-fix.patch` + teste de regressão);
  `rexglue codegen` regenerou 1176 arquivos sem alterações de conteúdo e sem avisos de branch não resolvido.
- **Validação final:** Release e Debug limpos buildam e passam smoke; PresentMon no Release: 23,7 fps base (CPU ~544–564%), cap 20 fps 18,7 fps/CPU 516%, 3 núcleos 16,6–17,4 fps/CPU ~267–269% (knobs de prioridade/afinidade/async sem ganho relevante; resolução/cap não aliviam CPU).
- **Port ARM64/Switch:** spike Linux ARM64 em Docker/QEMU configurou `linux-arm64` (Clang 21 + GCC 13, Vulkan ON) e gerou `librexbase.so`/`librexppc.so`/`librexkernel.so`/`librexapp.so` ELF64 AArch64 (`e_machine=0xB7`); build completo inviável sob QEMU (>70 min) — ver `docs/ARM64_BRINGUP.md`. Android NDK 27/28 tem Clang 19 (<20) e falta `rex/main_android.h`; devkitA64 GCC16.1+libnx sem deko3d; Windows ARM64 sem CRT MSVC.
- **Aberto:** passada manual opcional com controle físico; otimização profunda de CPU/GPU e port ARM64/Switch (ver auditoria).
  profunda de CPU/GPU e port ARM64/Switch (resolução <1x, threads/afinidade, backend deko3d/Vulkan).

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
