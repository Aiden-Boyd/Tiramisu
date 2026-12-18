# Tiramisu release change map — next release candidate (`0.2.54.0`)

Status: Finalized for `v0.2.54.0` release. Full publication notes: [release-notes-v0.2.54.0.md](release-notes-v0.2.54.0.md).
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


## 4. Verification of release-note claims (2026-12-18)

Checked against `git log v0.2.52.0..8bf981a` (65 commits) and the diffs for those commits.

- **Confirmed new since `v0.2.52.0`:** everything listed in section 2, plus the launcher `auto_launch` setting (`036a21b`, restored in `2c598c9`), disc overlay/loader mounted-image consistency (`5acdcff`), the `game:`/`ms-appx:` VFS drive mapping and the `steam_api64.dll` `DllMain` hang workaround (both in `036a21b`), the host-build MSVC STL atomic hardening (`tools/build-host.sh`), and the TFX test-determinism fixes (`2bcfa16`, `281b5cc`).
- **Already in `v0.2.52.0`, so not release-note items for `0.2.54.0`:** the Celeste `stb_vorbis_info` ABI overflow fix, the FADPCM/FSB5/Wwise codec ports, the Cuphead D3D11 `ResizeTarget(0, 0)` and sRGB blit fixes, the VFS case-insensitive fallback, ISO/CUE discovery, the universal stub fallback, and the EOS/Galaxy bridges. Their source files are unchanged in this range, or the relevant code already existed at the tag.
- **Still open:** `fsb_decode` defaults to off (`src/host/settings.h`). No hardware verification of `0.2.54.0` is recorded.

## 5. Late swarm commits (merged for `v0.2.54.0`)

| Commit | Summary | Area |
|---|---|---|
| `4805052` | Fix UB caught by ASan/UBSan in guest audio, dinput, profile strings, shell PIDLs, UTF-16 conversion | Sanitizer |
| `014e54a` | Link `bridge_membudget` into `libfmod-real.so` and shim host services | Mono Bridges |
| `4fcfce5` | Relink fixed-base guest outside ASan shadow, full stage5 audio mask, `LP_NUM_THREADS=1` | Sanitize Gate |
| `60070a1` | Implement `BinkGetFrameBuffersInfo` & `BinkGetRealtime` + `tests/test_bink_gap.cpp` | Bink 2 |
| `9463172` | 12 D3D12 bridge hardening fixes + `tests/test_d3d12_harden.cpp` | D3D12 |
| `55139ab` | Harden FMOD/ACM/Ogg/WAV/FSB5 codec bridges against malformed input | Audio |
| `8a84892` | Harden ISO9660/UDF/CUE parsing and case-insensitive VFS path resolution | VFS / ISO |
| `d8157b6` | Harden PE32/x86 interpreter bounds, flags, divides, string ops, and missing-import stops | PE32 / x86 |
| `1fcbfee` | Harden settings, crash_report, update_check asset paths, and webxfer build | Host UI |
| `641f42a` | Harden OpenGL, D3DX9, GDI, and GDI+ against malformed guest input | Graphics |
| `93f8b64` | Initial `v0.2.54.0` release notes and change map | Docs |
| `cfc241f` | Wire `test_bink_gap` and `test_d3d12_harden` into `build-test.sh` and `sanitize-gate.sh` | Test Gates |
| `a56f0e5` | Fix 2-subresource stack array sizing in `tests/test_d3d12_harden.cpp` | D3D12 Tests |

Offline verification gates on final code: `build-test.sh` PASS (`BT_RC=0`), `sanitize-gate.sh` 80/80 PASS (`SAN_RC=0`), `title-matrix.py --check` PASS (`5 rows, all evidence present`, `TM_RC=0`).
