# Tiramisu release change map — next release candidate (`0.2.54.0`)

Status: Planning document on `master` (no release tag or GitHub release cut yet).
Updated: 2026-12-18 (America/New_York).

## 1. Version baseline

| Item | Value | Notes |
|---|---|---|
| Latest published GitHub release | `v0.2.52.0` (`3c0e0ad`) | 4 assets: `Tiramisu.msix`, `dev.cer`, `Tiramisu-EdgeSpoof.msix`, `edge-dev.cer` |
| Next candidate version on `master` | `0.2.54.0` | Set in `package/AppxManifest.xml` and `src/host/telemetry.cpp` (`k_fallback_app_version`) |
| Runtime guest ABI word (`src/host/main.cpp`) | `0x00020000u` | Preserved for `guest_hello` / `TiramisuHostQueryBuild` compatibility |
| `README.md` status | Aligned | References `v0.2.52.0` as latest published release and `0.2.54.0` as in-development candidate |

## 2. Integrated changes since `v0.2.52.0`

### Memory-budget governor & audio memory headroom
- **5 GB memory-budget governor active eviction** (`src/trt/bridge_membudget.cpp`, `src/trt/bridge_mem.cpp`, `tests/test_membudget.cpp`): thread-safe, reentrancy-guarded pressure callback registry firing at 80%, 90%, and one-shot 100% pre-refusal retry; automatic LRU eviction of clean mapped views under pressure.
- **FMOD Studio PCM cache pressure eviction** (`src/trt/bridge_fmod_studio.h`, `src/trt/bridge_fmod_studio.cpp`, `tests/test_membudget.cpp`): trims unused (`use_count() == 1`) decoded PCM entries oldest-first under 80%/90%/100% memory pressure with `std::try_to_lock` (zero deadlock risk; playing voices unaffected).
- **`fsb_decode` config & profile test coverage** (`tests/test_settings.cpp`): verifies default-off console gate, INI round-trip, and per-title `tiramisu.profile.ini` override.

### Managed runtime & Win32 / CRT / PE32 compatibility
- **`mscoree` ABI & diagnostics** (`src/trt/module_table.cpp`, `tests/test_mscoree.cpp`): ABI-safe 6-arg `TRT_STDCALL` `CorBindToRuntimeEx` returning `CLR_E_SHIM_RUNTIME` and `DLL_*` reason diagnostics in `_CorDllMain`.
- **Portal/Source-tools, PE32 legacy CRT, VCOMP, desktop & registry bridges** (reconciled from `integration/reconcile-dec17`): 70+ Portal/Source-tools os-fallback APIs, PE32 legacy CRT and serial VCOMP guest traps, 172 historic import routing audit (`docs/imports-052.md`, `tests/imports-052.tsv`), `RegGetValue`/`RegEnumValue` layout & privacy fixes, USER32 drawing/menu/control tracking, PE32 stack range bounds before commit, and `brown-merge` runtime/host wiring port.

### Graphics & Audio subsystems
- **D3D8 & D3D9 stateful device getters/setters** (`src/trt/bridge_d3d8.cpp`, `src/trt/bridge_d3d9.cpp`, `tests/test_d3d8.cpp`, `tests/test_d3d9.cpp`): stateful `Material`, `Light`/`LightEnable`, `ClipPlane`, `ClipStatus`, `TextureStageState`, `SamplerState`, `Transform`/`Viewport`/`RenderState`, `CurrentTexturePalette`, `GammaRamp`, and `ValidateDevice`.
- **D3DX9, OpenGL, GDI+, XAudio2, HTTPS/TLS** (reconciled from `integration/reconcile-dec17`): host `D3DCompile` shader compilation & SM2 assembly tokens, D3DX mounted-drive file routing, WEBFISHING FBO EXT + `glBlitFramebuffer`, legacy OpenGL selection/feedback & integer fixed-function state, GDI+ clipped dashed lines & gradients, XAudio2 channel matrix mixing & effect validation, and bounded OS-TLS HTTPS transport.

### Launcher, telemetry & build gates
- Priority fault telemetry family retention across fault bursts, zero-frame running marker retirement, PE32 interpreter stop reporting, isolated disc-image fixtures, `TRT_JOBS` propagation to FAudio/FNA3D sub-builds, and hardened `sanitize-gate.sh` / `tsan-gate.sh`.

## 3. Pre-release checklist (before tagging `v0.2.54.0`)

1. Build and sign `Tiramisu.msix` and `Tiramisu-EdgeSpoof.msix` (ensure both `dev.cer` and `edge-dev.cer` are present in `out/`).
2. Run live Xbox Series S smoke verification (`hello` fixture + screenshot/log).
3. Dogfood Celeste with `fsb_decode=1` on Xbox Series S before considering flipping `fsb_decode` default-on.
4. Cut git tag `v0.2.54.0` and publish GitHub release assets only after hardware verification passes.
