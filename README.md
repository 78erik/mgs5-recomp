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
- **Otimização de host (Fase 3):** `gpu.xenos.execute_unclipped_draw_vs_on_cpu = true` em
  `rexglue_mgs5/resources/mgs5.toml` elevou o Release (i3-10100F + RX550, 1280×720) de
  ~23,6–23,7 → ~37,0–37,2 fps no boot/loading e ~19,05 → ~27,30 fps no prólogo jogável; o gargalo
  restante no host é GPU (~98–100%).
- **Cross-compile Linux ARM64 (Fase 3):** SDK completo `linux-arm64` (16 `librex*.so` + `rexglue` ELF64 AArch64; 961 alvos em 531 s) e `mgs5` Linux ARM64 (PIE 134,9 MB, 592 passos; runtime `.so` ao lado em `G:\tools\rexglue-mgs5-arm64-out\linux-arm64`); scripts em `docs/arm64-cross/`, detalhes e smoke QEMU em `docs/ARM64_BRINGUP.md`.
- **Patches do SDK:** `patches/README.md` (`runtime-fixes` + `codegen-fix` + `runtime-perf`; instrumentação temporária removida).

## Clean-room

Nenhum arquivo proprietário do jogo (XEX, assets, conteúdo instalado, capturas) é
versionado. `game/`, `generated/`, builds (`out/`, `build/`), `user/`, cache e capturas são
ignorados pelo git; é necessário ter o dump do jogo localmente.

## Uso rapido (Windows)

1. Tenha um dump local do jogo (com `Default.xex` e a pasta `4B4E085E`).
2. Execute `setup_rom.cmd` (ou `powershell -ExecutionPolicy Bypass -File .\setup_rom.ps1`) e selecione a pasta do jogo.
   - O script salva o caminho em `rexglue_mgs5/game_path.txt` (local, ignorado pelo git) e cria o junction `game/Metal Gear Solid V The Phantom Pain`.
3. Compile: `cmake --build rexglue_mgs5/out/build/win-amd64 --config Release --target mgs5 -j 4`
4. Rode: `.\rexglue_mgs5\run_mgs5.ps1`

O caminho da ROM nao e commitado; cada pessoa aponta para a propria copia local.
