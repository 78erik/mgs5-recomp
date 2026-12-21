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

8. **Abertura “desfocada” — não é bug (falso positivo):** capturas do usuário em `capturas/captura_01..08.png` mostram os créditos oficiais sobre hospital em bokeh/DOF; frames Release (`capturas/release/frame_01200..05700.png`) mostram a montagem vermelha nítida, créditos sobre cena desfocada e foco progressivo até o hospital nítido (`frame_04950.png`), com o prólogo interativo renderizando correto. É efeito cinematográfico/de visão intencional, sem warnings/erros `gpu`; nenhuma ação de código necessária.

9. **Codegen: branch condicional interno marcado como unknown (`0x84026B34 -> 0x84026B3C` e `0x84026B28 -> 0x84026B38`):** ao avançar o prólogo além do right stick, `sub_840269A0` abortou com `SIGABRT`/`REXCPU_FATAL("Unresolved branch from 0x84026B34 to 0x84026B3C")`. No C++ gerado os labels `loc_84026B38`/`loc_84026B3C` existem no mesmo function body; a troca local dos dois `REXCPU_FATAL` por `goto loc_...` (correção semanticamente exata: `beq cr6 -> loc_84026B38`, `bne cr6 -> loc_84026B3C`) eliminou o crash e o jogo seguiu até a tela de perfil (`Enter your name`/`BIRTHDAY`). Causa provável no analisador (`is_internal_target`/`func_end` ou `FunctionGraph::ClassifyTarget` não aceitando targets em labels/blocos não contíguos); corrigir no gerador e regenerar para tornar reproduzível (o `generated/` é local/ignorado).

## Open Issues — ReXGlue runtime (Fase 2C/2E)

- **Baixo FPS / uso alto de CPU/GPU:** Release ~21–24 fps no i3-10100F + RX550 (1280×720/640×360;
  GPU ~98% a 720p; 5 threads guest saturadas, ~500–600% CPU). Com afinidade em **3 núcleos**:
  14,5 fps a 720p e 16,1 fps a 360p (~260–270% CPU), simulando o orçamento de CPU do Switch.
  Flags de codegen (`*_as_local`, `forward_stack_stores`) quebraram o boot e foram revertidas;
  `-march=native` descartado (alvo ARM64). `app.cache_root` funciona (67 shaders/80 pipelines em
  2/11 ms no warm, ~27 KB) mas não muda o FPS sustentado. Próximos: otimização de threading/backoff,
  resolução interna <1x, cache pré-compilado e port ARM64/Switch (sem backend no SDK v0.11).
- **Input/gameplay contínuo:** controle USB real reconhecido (`sdl3,xinput`, 580 mappings);
  right stick/câmera, perfil (`XamShowKeyboardUI`/aniversário), avatar e opções de menu validados.
  Falta validar com controle físico o gameplay contínuo (andar/interagir) após a cena do prólogo.
- **Codegen v0.11.0:** branches internos não resolvidos em `sub_840269A0` (`0x84026B28 -> 0x84026B38`,
  `0x84026B34 -> 0x84026B3C`); corrigido apenas em `generated/default/mgs5_recomp.246.cpp` local.
  Corrigir no gerador (análise de targets/blocos) e regenerar para builds limpos.

## Remaining Known Limitations (ReXGlue / Fase 2)
- Instrumentação temporária removida do SDK; os testes automatizados de input anteriores dependiam
  dela (patch antigo disponível no histórico do git até `f824acc`).
- Sem backend Switch/deko3d e sem controles de resolução <1x/afinidade para ARM no SDK v0.11.
- Gameplay contínuo com controle real (além de menus/right stick) ainda não validado de ponta a ponta.
