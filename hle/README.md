# MGS5 HLE Skeletons (Phase 2 kickoff)

Location: `G:/pro/recomp/hle`

This folder contains initial HLE module boundaries/interfaces and stubs for integrating the XenonRecomp-generated output (`G:/pro/recomp/generated/mgs5`) with a ReXGlue-based runtime.

## Contents

- `docs/IMPORT_INVENTORY.md` — categorized `__imp__*` inventory extracted from `ppc_func_mapping.cpp`.
- `include/hle/*.h` — module interfaces (XMA/audio decode, filesystem/content, input, save).
- `src/*.cpp` — stub implementations / placeholders.

## Module status

| Module | Status | Notes |
|---|---|---|
| XMA (`audio_xma`) | skeleton | Interface defined for FFmpeg/libavcodec-backed XMA decode feeding PCM; implementation TODO. |
| FS (`fs_device`) | skeleton | Nt* file/device operations + path/content mount abstraction; STFS/XContent hooks TODO. |
| Input (`input_xam`) | skeleton | Xam/XInput-style state/capabilities mapping; TODO. |
| Save (`save_system`) | skeleton | Save service over FS/XContent + offline profile stubs; TODO. |

## Next integration steps

1. Bind these interfaces to the ReXGlue runtime/kernel dispatch once runtime sources/build are available.
2. Wire resolved `__imp__*` handlers from `generated/mgs5/ppc_func_mapping.cpp` to module implementations.
3. Add unit tests per module (decoder wrapper, path mapping, input translation, save atomicity). XMA backend target: **FFmpeg/libavcodec** (mockable behind `IXmaDecoder`).
4. Update `docs/HLE_STATUS.md` with `provided/partial/stub/missing/custom` classifications from real traces.