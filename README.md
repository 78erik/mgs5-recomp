# MGS5 Recomp

Recompilação de *Metal Gear Solid V: The Phantom Pain* (Xbox 360, TU11, `0x4B4E085E`)
para hosts x86-64/ARM64 via **ReXGlue** (XenonRecomp/ReXGlue SDK v0.11.0) com renderer
Xenos → D3D12.

## Estado atual

- **Caminho principal (Fase 2B+):** projeto ReXGlue em [`rexglue_mgs5/`](rexglue_mgs5/README.md)
  — boot → título → perfil/avatar → **Prologue: Awakening** (cutscene e cena 3D do hospital,
  visão em primeira pessoa) renderizando via D3D12 em Release, com input de controle USB
  (XInput/SDL3) e save persistente.
- **Runtime custom legado (referência/fallback):** `src/main.cpp` + `src/hle_stubs.cpp`
  (headless com GPU handshake; boot lógico documentado em `docs/PROJECT_STATE.md`).
- **Docs:** `docs/PHASE2_PLAN.md`, `docs/adr/0001-renderer-integration.md`,
  `docs/CRASH_TRIAGE.md`, `docs/HLE_STATUS.md`, `docs/SHADER_LOG.md`.
- **Patches do SDK:** `patches/README.md` (apenas os fixes de runtime; instrumentação temporária removida na limpeza).

## Clean-room

Nenhum arquivo proprietário do jogo (XEX, assets, conteúdo instalado, capturas) é
versionado. `game/`, `generated/`, builds (`out/`, `build/`), `user/`, cache e capturas são
ignorados pelo git; é necessário ter o dump do jogo localmente.
