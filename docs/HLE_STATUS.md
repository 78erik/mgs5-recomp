# HLE Status

**Phase:** 2 bring-up (runtime integrated, boot -> title -> mission verified on Windows x86-64)
**Owner:** Anvil (Runtime/HLE)
**Target:** MGS5: The Phantom Pain (Xbox 360, TU11, `0x4B4E085E`) - offline single-player first.
**Generated code:** `G:\pro\recomp\generated\mgs5` (734 files, ~605 MB, 186,799 functions; XenonRecomp Phase 1 + post-patches).

## ReXGlue runtime — caminho principal (Fase 2C/2D/2E)

- **Projeto:** `rexglue_mgs5/` (ReXGlue SDK v0.11.0; runtime/HLE do SDK + GPU Xenos emulada,
  backend padrão Vulkan, D3D12 selecionável).
- **Validado no Release:** boot → avisos → título (`PRESS START BUTTON`) → perfil
  (`XamShowKeyboardUI`/aniversário) → cutscene → customização de avatar (`Use this avatar? → Yes`)
  → loading → **Prologue: Awakening** (hospital/cutscene/visão em primeira pessoa no quarto), sem
  erros de GPU/crash. Save persistente em `user/.../00000001/TPP_SAVE_DATA`.
- **Input:** controle USB/XInput reconhecido (`sdl3,xinput` + `gamecontrollerdb.txt`, 580 mappings);
  right stick/câmera, perfil e avatar validados via harness temporário (removido na limpeza).
- **Fixes locais do SDK (patch `patches/rexglue-mgs5-runtime-fixes.patch`):** `WorkspaceHeap::Reinitialize`
  preservando a referência de `XAMTitle::workspace` e remoção do `REX_ASSERT(flags == 0)` em
  `XamEnumerate` (aceita flags não-zero).
- **Limpeza:** instrumentação temporária (`[dbg-swap]`, dump de frames, streams `REX_TEST_AUTO_A..I_*`,
  `REX_TEST_AUTO_KEYBOARD_TEXT`) removida do SDK; DLLs Release/Debug recompiladas/instaladas limpas;
  smoke test pelo `run_mgs5.ps1` passou (janela 1280×720, 0 erros, controle conectado).
- **Desempenho:** ~21–24 fps no host i3-10100F (GPU ~98% a 720p); 14,5–16,1 fps com afinidade em
  3 núcleos (~260–270% CPU). Cache de shaders/pipelines habilitado; flags de codegen arriscadas
  revertidas.
- **Gameplay contínuo:** save → CONTINUE → loading → prólogo jogável (HUD MAP/MOVE, Snake
  rastejando, câmera e crawl até a porta) validado no build limpo/regenerado; codegen corrigido no
  gerador (`rexglue-mgs5-codegen-fix.patch`), regenerado sem branches não resolvidos.

_As seções abaixo descrevem o runtime custom legado (referência/fallback headless)._

## Latest Runtime Verification (2026-12-20)
- **Build:** `cmake -S . -B build` + `ninja -C build -j 4` (Windows x86-64 Debug) succeeds.
- **Boot verified:** engine init -> `Seq_Demo_StartTitle` -> `Seq_Demo_StartHasTitleMission` -> opening demo -> title prompt (`title_sequence.StartPressStartMenu`).
- **Title/menu verified:** `PressStart`/title menu -> `Seq_Game_PushStart` -> `Seq_Game_TitleMenu` -> `GameStart` -> `Seq_Demo_CheckDlc` -> `Seq_Game_ChunkLoading` -> `Seq_Game_ChunkInstalled`.
- **Mission verified:** `TppMission.Load` (`s10010`) -> `Seq_Mission_Prepare` -> `Seq_Demo_Flashback` -> `Seq_Demo_FewDaysLater0` -> `Seq_Game_FewDaysLater0` -> `Seq_Demo_FewDaysLater1` -> `Seq_Game_FewDaysLater1` -> `Seq_Demo_FewDaysLater2_NG0`.
- **Actual implementation location:** `src/hle_stubs.cpp` + `src/main.cpp` (the `hle/` directory still contains interface skeletons only). Implemented areas exercised by boot: guest memory layout, kernel threads/events/mutants/semaphores/timers/WaitFor*, file I/O + content/STFS save paths, XInput script injection, XAudio/XMA entry points, Lua host bridge hooks.
- **Not yet real:** host gamepad/keyboard input backend, XMA decode/playback (game uses bounded fallback), full XAudio2 render graph, online/DLC. First-run brightness and boot DLC check still use temporary Lua-level compatibility patches.
- **Diagnostics:** temporary per-probe instrumentation was removed from `ppc_recomp.565.cpp` (SoundSystem bypass restored) and recent `114/115/143/221/233/552/644` probe files; temporary diagnostic injection into `TppDemo.lua`/`TppSequence.lua` was removed from `hle_patch_lua_script`. Clean build re-verified end-to-end in `final2` (boot -> title -> title menu -> `TppMission.Load` `s10010` -> `Seq_Game_FewDaysLater0` -> `Seq_Demo_FewDaysLater2_NG0`).

_The original HLE planning matrix below is retained as historical roadmap context; actual verified status is described above._

## Environment / verification status

- **Recompiled C++ present:** yes (`generated/mgs5/ppc_recomp.*.cpp`, `ppc_func_mapping.cpp`, config/context headers).
- **ReXGlue base runtime/source in accessible workspace:** **not found** (cannot verify which HLE modules are already implemented). Treat coverage below as **expected ReXGlue baseline + MGS5 integration plan** until runtime is integrated.
- **Import evidence (from `ppc_func_mapping.cpp` / generated references):**
  - `__imp__XamInputGetState`, `__imp__XamInputGetCapabilities` (input path)
  - `__imp__XamContent*` (`CreateEx/Delete/Close/Flush/Resolve/Enumerate/...`, device/content APIs) (content/save-relevant)
  - `__imp__NtCreateFile/NtOpenFile/NtReadFile/NtReadFileScatter/NtWriteFile/NtClose/NtQuery*` (file I/O)
  - `XAudio2`/`XAUDIO`/`XMA` symbols referenced in generated recomp/shared files (audio path; exact API surface to confirm during integration)
  - `XMP/XAUDIO2/XMCORE/XAPOBAS` statically linked per XEX analysis (`docs/ANALYSIS.md`)

## Module plan and status

| Area | Priority | ReXGlue baseline (expected) | MGS5-specific / custom work | Status | Verification notes |
|---|---|---|---|---|---|
| Kernel / XAM / XBDM-adjacent imports (`xam.xex`, `xboxkrnl.exe`) | P0 | **Likely provided:** core syscall/kernel dispatch, threads/sync, memory, objects, timers, notifications, common `Xam*` stubs | Map/implement required `__imp__*` handlers used by MGS5 (from `ppc_func_mapping.cpp`), title/TU init-order quirks, heap/thread tuning, exception/setjmp edges, logging/tracing | `todo` (blocked on runtime integration) | Build import-usage inventory from mapping + link/runtime failures; prioritize symbols hit during boot. |
| Audio: XAudio2 (engine, voices, buffers, callbacks) | P0/P1 | **Likely partial:** baseline XAudio2 support in ReXGlue/Xenia-derived stacks is common but title-sensitive | Wire MGS5 init/callback flow, buffer submission/voice lifecycle, mixing/latency tuning, error handling compatible with statically linked libs | `todo` | Confirm actual XAudio2 API set/vtables from generated code & link symbols; add focused traces. |
| Audio: XMA decode/playback | P0/P1 | **Likely gap/partial:** XMA often needs explicit decoder integration | **Implement XMA decode path via FFmpeg/libavcodec** (preferred), integrate decoded PCM into XAudio2 voice pipeline, handle streaming/chunking/context/state, sync A/V timing as needed | `todo` | Keep decoder behind narrow interface for testability; validate format(s) used by MGS5 assets at runtime. |
| FS: standard file/device I/O & path mounting | P0 | **Likely provided:** VFS/device mounts, Nt* file operations, host path mapping | MGS5 content/install/update path mapping, case/path quirks, streaming read patterns/perf, mount order | `todo` | Use observed `Nt*`/file APIs to drive minimal boot-first implementation. |
| FS: STFS / XContent (containers, metadata, device/content ops) | P1 | **Likely partial:** XContent/STFS support varies by completeness | Validate/support MGS5 save and content flows using observed `XamContent*` APIs (create/open/close/flush/resolve/enumerate/device state), mount/read/write semantics, offline-safe behavior | `todo` | Even offline, container semantics may gate save/profile operations. |
| Input: XInput/XAM input | P1 | **Likely provided/partial:** controller state/caps APIs commonly available | Implement/verify `XamInputGetState/GetCapabilities` and related paths, offline defaults, deadzone/rumble mapping, multi-controller later | `todo` | Prioritize menu navigation and basic gameplay control; unit-test state translation. |
| Save system (profile/user + content-backed persistence) | P1 | **Likely partial:** depends on kernel+FS/XContent correctness | Offline user/profile binding stubs, save slot enumeration/create/load/write/flush, atomic/consistent writes, path/container conventions, corruption guards | `todo` | Treat as a first-class module (separate boundary/tests) backed by FS/XContent abstractions. |
| Network: XNet/XLive/online/FOB | P2 (MVP defer) | **N/A for offline MVP** | **Stub-first deterministic offline behavior** for sign-in/services/matchmaking/FOB entry points; ensure no blocking/hangs; log unsupported calls | `todo` (stub plan) | Scope limited to single-player; real online deferred (Phase 5+). |
| Video/Xenos pipeline | (tracked) | **Likely provided** via XenosRecomp/ReXGlue renderer stack (title-heavy bring-up) | Graphics-track integration/compatibility | `todo` (not primary) | Dependency for visible progress; coordinate with graphics/shader track. |

## Phase 2 implementation priorities (Anvil)

1. **Runtime bring-up & HLE inventory (immediate once ReXGlue integrated)**
   - Enumerate all resolved/unresolved `__imp__*` symbols from generated mapping and runtime link/load.
   - Classify each as `provided / partial / stub / missing / custom` with owning module and boot criticality.
   - Add tracing hooks/counters around kernel, XAM, file, content, input, and audio entry points.
2. **P0 boot path:** kernel/XAM essentials + Nt*/VFS file I/O + minimal content mounting required to reach early init/title.
3. **P1 input/audio/save (parallelizable by interface):**
   - **Input:** Xam/XInput state/caps path sufficient for menus and core controls (unit-test translation/mapping).
   - **Audio:** XAudio2 graph/voices/buffers first, then **XMA decode via FFmpeg/libavcodec** feeding PCM to voices (unit-test decoder wrapper and packet/stream handling in isolation).
   - **FS/STFS/save:** XamContent + mount/path/container behavior needed for save enumeration and read/write flows; unit-test path mapping, container ops, and save serialization/atomicity helpers.
4. **P1/P2 offline network hardening:** stub online/XLive/FOB calls to non-blocking deterministic results with telemetry.
5. **Continuous:** update this file from assumptions to verified status as symbols are exercised in boot/runtime traces.

## Kickoff artifacts (Phase 2)

- **Import inventory:** `G:\pro\recomp\hle\docs\IMPORT_INVENTORY.md` (277 unique `__imp__*` symbols from `ppc_func_mapping.cpp`, categorized).
  - `kernel_xam_other`: 183, `network`: 61, `fs_nt`: 12, `content_save` (`XamContent*`): 10, `input`: 4 (`XamInputGetCapabilities/GetKeystrokeEx/GetState/SetState`), `audio_xaudio_xma`: 7 (`XAudioGetSpeakerConfig`, `XAudioGetVoiceCategoryVolume`, `XAudioRegister/UnregisterRenderDriverClient`, `XAudioSubmitRenderDriverFrame`, `XMACreateContext`, `XMAReleaseContext`).
- **HLE skeletons/interfaces:** `G:\pro\recomp\hle\` (`README.md`, `include/hle/{xma_decoder,fs_device,input_xam,save_system}.h`, `src/*.cpp`) — stub implementations with FFmpeg/libavcodec-targeted XMA decoder interface, Nt*/mount FS abstraction, XAM input mapping, and save-service boundary.

## Next actions / gaps

- [ ] Integrate ReXGlue runtime/build system against `generated/mgs5` outputs and confirm actual HLE coverage (`provided/partial/stub/missing/custom`).
- [ ] Bind `__imp__*` handlers to `hle` module implementations (prioritize boot-critical kernel/XAM + Nt*/XamContent/XamInput/audio).
- [ ] Implement XMA decode backend (**FFmpeg/libavcodec**) behind `hle::audio::IXmaDecoder` and add unit tests/mocks.
- [ ] Flesh out FS/STFS-XContent behavior needed by `XamContent*` save flows and implement `ISaveSystem` persistence/atomicity with unit tests.
- [ ] Document per-module test targets/commands once build scaffolding exists.
