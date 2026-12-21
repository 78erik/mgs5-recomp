# Shader Log

## Failing Shaders
(none observed in the ReXGlue/D3D12 runtime so far)

## Translation / Storage (ReXGlue Release, 2026-12-20)

- Short offscreen runs (640x360, `--gpu.vsync=false`, intro screens) translate shaders on
  demand and create D3D12 pipelines without GPU warnings/errors.
- `app.cache_root` persistent storage verified (`--cache_root=G:/tools/rexglue_mgs5/cache_bench`):
  - files: `shaders/shareable/4B4E085E.xsh` (21,584 bytes) and
    `shaders/shareable/4B4E085E.rtv.d3d12.xpso` (5,772 bytes), ~27 KB after ~500 swaps;
  - warm start log: `Translated 67 shaders from the storage in 2 milliseconds` and
    `Created 80 graphics pipelines (not including reading the descriptions) from the storage in 11 milliseconds`;
  - FPS: no cache 24.11, cold cache 24.31, warm cache 24.15 (CPU ~527–600%), i.e. the
    cache removes repeated translation work (~13 ms at this point) but the sustained rate
    remains bounded by the guest CPU threads (5 guest threads saturated on i3-10100F).
- The project default config enables `cache_root = "cache"` to reduce shader/pipeline
  hitches on later scenes; it is not expected to raise sustained FPS.
- Repo-built Release (`rexglue_mgs5/out/build/win-amd64/Release`) sanity via `run_mgs5.ps1`:
  cold run created cache files (5,556 B `.xpso` + 20,624 B `.xsh`); warm run log:
  `Translated 64 shaders from the storage in 2 milliseconds` and `Created 77 graphics pipelines ... from the storage in 11 milliseconds`.
  No GPU errors/warnings; only known `argv.txt`/`XMsgStartIORequestEx` noise.

## Non-bugs / Visual Effects
- Opening credits and hospital waking sequence appear heavily blurred/defocused in user captures and
  Release frames 2700-4800; this is intentional depth-of-field/vision blur (sharp hospital from frame
  4950 on, red stylized montage clean). No shader translation failures or GPU warnings observed.
