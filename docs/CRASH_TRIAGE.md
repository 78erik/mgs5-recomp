# Crash Triage

## Active Crashes
- None in the verified boot -> title -> title menu -> `TppMission.Load` (`s10010`) -> `Seq_Game_FewDaysLater0` path.
- Last validated build: debug x86-64, `final1` run (2026-12-20), no bypasses in `sub_83D68668` (SoundSystem) and no Lua diagnostic script injection.

## Resolved Issues
1. **Null RIP at 0 after `_xstart`**
   - Cause: function lookup table not populated.
   - Fix: populate PPG func mapping / stack in guest space; boot executes into engine init.
2. **Hangs/corruption from dropped XenonRecomp instructions**
   - Cause: recompiler emitted comments for unsupported/update-form PPC instructions and `bdzf`/`bdnzt` switch branches; tail-call targets (`// ERROR`) were unresolved.
   - Fix: `tools/patch_dropped.py` handlers (`lvehx`, `vcfpuxws128`, update loads/stores, `subfze`, `mulhw` etc.), `tools/patch_bdzf.py`, `tools/gen_switch_tables.py`, generated tail helpers (`ppc_tail_<addr>`), `tools/patch_d3dpack.py` for `vupkd3d128`/`vpkd3d128`.
3. **Lua protected-call / longjmp crashes**
   - Cause: recompiled Xbox 360 CRT `setjmp`/`longjmp` cannot unwind host C++ stack; Lua uses it for `luaD_rawrunprotected`.
   - Fix: host `setjmp`/`longjmp` implementations snapshotting/restoring `PPCContext` in `ppc_recomp.642.cpp` (`tools/apply_manual_fixes_642.py`).
4. **Heap/file-list guard crashes**
   - Fix: manual `sz==0` / absurd-count guards in `ppc_recomp.0.cpp` (`tools/apply_manual_fixes.py`).
5. **Thread sync / timebase bad behavior**
   - Fix: guest spinlocks backed by host mutexes keyed by guest object; `mftb` and `KeQueryPerformanceFrequency` driven by host QPC at 49.875 MHz.
6. **Opening demo stuck waiting on SoundSystem stream**
   - Cause: XMA/stream component reported not ready in the current audio HLE.
   - Fix: removed temporary `r30=1` bypass; the game's own bounded fallback path is used instead. Clean final run (`final2`) verified without the bypass.
7. **Apparent Lua exception instability during TppUiStatusManager/Tpp.SetGameStatus calls**
   - Cause: temporary diagnostic `__deilog`/`__seqlog` Lua injection rewriting `demolog.txt` could raise exceptions inside wrappers (e.g., during `Seq_Demo_Flashback` fade).
   - Fix: removed diagnostic Lua script injection entirely from `hle_patch_lua_script`; title/mission flow then proceeds normally.

## Open Issues — ReXGlue runtime (Fase 2C)

- **Texturas na cutscene inicial (a confirmar):** o usuário relatou texturas bugadas na cutscene inicial, mas a cena 3D do hospital renderiza corretamente. Capturas controladas do Release (`capturas\release\`, frames 1200–5700) mostram sequência vermelha estilizada e créditos sobre cena fortemente desfocada, com foco nítido no hospital em `frame_04950.png` — o desfoque parece efeito cinematográfico intencional; sem warnings/erros `gpu` no log. Confirmar com o usuário o trecho exato e, se necessário, investigar com dump de shaders/texturas em capturas de maior frequência.
- **Baixo FPS / CPU alta (Release):** build Release `-O3 -DNDEBUG` fica em ~21,4 fps (vsync) / ~24,1 fps (`--gpu.vsync=false`) na intro, com ~500-600% de CPU (5 threads guest saturadas + 1 apoio; i3-10100F 4c/8t). O gargalo é o código guest recompilado, não o renderer (`GPU Commands` ~18%). Flags de otimização de codegen (`*_as_local`, `forward_stack_stores`) quebraram o boot e foram revertidas; `-march=native` foi descartado por portabilidade (alvo final ARM64). `app.cache_root` foi testado: funciona (67 shaders/80 pipelines em 2/11 ms no warm, ~27 KB), mas FPS fica em 24.11/24.31/24.15 (sem/frio/quente), ou seja, sem ganho sustentado; cache habilitado por padrão para reduzir hitches. Ver ADR 0001 e `SHADER_LOG.md`.
- **Input:** controle USB real validado até user 0 (`sdl3,xinput` + `gamecontrollerdb.txt`); falta validar botões/sticks no jogo e o right stick da missão.

## Remaining Known Limitations
- Host audio (XAudio2/XMA) and host input are still HLE stubs; boot relies on script input env vars for automated menu/mission driving.
- Compatibility Lua workarounds for first-run brightness calibration and boot DLC check remain in `hle_patch_lua_inplace`/`hle_patch_lua_text` until real HLE covers those flows.
- Debug build performance is slow during the opening demo; Release build is not complete.
