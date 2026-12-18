# Tiramisu v0.2.54.0 — Release Notes

> **Sorry this release took so long — it was a massive improvement, and I was waiting on additional hardware to test.**

> **Release:** **v0.2.54.0** (79 commits since **v0.2.52.0** (`3c0e0ad`), 170 files changed). Everything below was checked against `git log v0.2.52.0..HEAD`, the commit diffs, `docs/known-issues.md`, `docs/gap-worklist.md`, `docs/release-change-map.md`, and the final offline verification gates. Unless a line says otherwise, each change has been verified by the offline test gates only, not on console hardware.

---

## Highlights

- **Memory headroom.** The 5 GB memory-budget governor now actively frees memory under pressure. It calls registered eviction callbacks at 80%, 90% and 100% and trims clean, least-recently-used mapped views. The FMOD Studio decoded-PCM cache is wired into it, so unused decoded audio is released before the budget runs out.
- **Real D3D8/D3D9 device state.** Material, lights, clip planes, texture stage and sampler state, palettes and gamma ramps now have stateful getters and setters instead of stubs.
- **D3DX9 shader compilation.** \`D3DXCompileShader\` goes through the host \`D3DCompile\` and produces real DX9 bytecode with a CTAB. SM2 assembly tokens are real, and invalid or unavailable compilation is rejected. D3DX image, mesh and effect files are loaded through mounted guest drives.
- **Much wider Win32/PE32 compatibility.** Many os-fallback APIs are now bridged for Portal/Source tools (70 APIs), Outlast, Umineko/OMORI/Undertale, Garry's Mod tools, Binding of Isaac, Geometry Dash, Half-Life/TETR.IO, horizon-launcher, Unleashed and others. PE32 legacy CRT and serial VCOMP imports now route through guest traps. All 172 historic import requests in the release regression set were checked against the loader routes.
- **Managed runtime.** \`mscoree!CorBindToRuntimeEx\` now follows the correct 6-argument stdcall ABI and returns \`CLR_E_SHIM_RUNTIME\` deterministically. \`_CorDllMain\` logs the DLL reason by name.
- **Better diagnostics.** Fault backtraces are recorded as priority telemetry events, distinct diagnostic families survive bursts of fault frames, zero-frame "running" markers are retired, and PE32 interpreter stops and confirmed mapping failures are explained in plain language.
- **OpenGL, GDI/GDI+, XAudio2 and HTTPS.** Adds the FBO EXT surface and a real \`glBlitFramebuffer\` copy, legacy OpenGL selection/feedback, real boolean GDI clipping, GDI+ dashed lines and gradients, XAudio2 channel-matrix mixing, and HTTPS over the OS TLS stack with bounded reads.

---

## Graphics & Rendering

### Direct3D 8 / Direct3D 9
- **Stateful device getters/setters** (\`46fc8c1\`, \`src/trt/bridge_d3d8.cpp\`, \`src/trt/bridge_d3d9.cpp\`, \`tests/test_d3d8.cpp\`, \`tests/test_d3d9.cpp\`):
  - D3D9: \`Material\`, \`Light\`/\`LightEnable\`, \`ClipPlane\`, \`ClipStatus\`, \`TextureStageState\`, \`SamplerState\`, \`CurrentTexturePalette\`, \`GammaRamp\` (identity by default, then round-trips) and \`ValidateDevice\`.
  - D3D8: \`Transform\`, \`Viewport\`, \`Material\`, \`Light\`/\`LightEnable\`, \`ClipPlane\`, \`RenderState\`, \`ClipStatus\`, texture stage state, palette and \`ValidateDevice\`.
  - What it fixes: games that set this state and later read it back no longer get stub answers.
- **\`DwmGetCompositionTimingInfo\`** (\`73cabe5\`): checks \`cbSize\` and reports 60 Hz composition timing. This was added for the horizon-launcher os-fallback surface.

### D3DX9
- **Host \`D3DCompile\`** (\`c073ba8\`): \`D3DXCompileShader\` compiles through the host \`D3DCompile\` and returns real DX9 bytecode plus the CTAB constant table.
- **SM2 assembly tokens** (\`d96cb5c\`): emits real Shader Model 2 assembly tokens. Compilation that is unavailable or invalid is rejected instead of returning a fake success. Blob validation and ownership through the exported function are covered by tests (\`5604fb3\`).
- **Mounted guest drives** (\`8fafd34\`): D3DX image, mesh and effect file I/O goes through mounted guest drives, and round trips are isolated in tests.
- **Filtering and save/load** (\`fd3cb20\`): box-filter mip generation, \`LoadSurfaceFromSurface\` stretch with color key, and \`SaveSurfaceToFile\`/\`SaveTextureToFile\` (A/W) through the VFS.
- **\`D3DX10CheckVersion\`/\`D3DX11CheckVersion\`** (\`cdb48e0\`): added for the Outlast surface.

### OpenGL
- **FBO EXT surface and \`glBlitFramebuffer\`** (\`6009637\`): adds the framebuffer-object EXT entry points and a real color copy through \`glBlitFramebuffer\`. This was added for WEBFISHING.
- **Immediate-mode coordinates and PE32 ABI** (\`3f50729\`): completes immediate-mode coordinates and the PE32 calling ABI, and validates framebuffer transfers.
- **Integer fixed-function state** (\`00afebd\`): routes integer fixed-function state and validates texture residency across PE32.
- **Selection and feedback** (\`dfe3867\`): implements legacy selection and feedback for immediate primitives and binds the state calls. Selection and feedback accept immediate points, lines, strips, triangles, quads and polygons. Array draws in those modes return an explicit GL error (\`docs/imports-052.md\`).

### GDI / GDI+
- **Boolean clipping** (\`0008c7a\`): \`ExcludeClipRect\` and \`ExtSelectClipRgn\` apply real per-pixel masks in every mode. \`PtVisible\`/\`RectVisible\` respect the mask, and \`SaveDC\` snapshots it. GDI+ \`SetClipRectI\` applies in every combine mode, and \`GdipResetClip\` is implemented.
- **Dashes, gradients and matrices** (\`fd3cb20\`): GDI+ dash patterns, an angled linear gradient brush, string alignment and line alignment, \`ImageAttributes\` color matrix and wrap modes, and bilinear interpolation.
- **Clipped dashed lines** (\`8f9c819\`): clipped dashed lines keep the pattern phase and use half-open gaps.
- **Undrawn DC clips** (\`f122132\`): clip queries on a DC that has not drawn yet are answered correctly.
- **USER32 drawing** (\`43422d9\`): rectangular edges, focus rectangles and measured text.

### TFX (test determinism)
- \`tools/build-test.sh\` pins Lavapipe to \`LP_NUM_THREADS=1\` so the \`test_d3d\` optical-flow checks are deterministic (\`2bcfa16\`).
- The live TFX pacing checks in \`tests/test_d3d.cpp\` raise their own thread to \`SCHED_FIFO\` priority 10 when the host allows it. This keeps host scheduler jitter out of the measurement. All 2.0 ms thresholds are unchanged (\`281b5cc\`).
- These are test-gate fixes. They do not change TFX runtime behavior.

### Carried over from v0.2.52.0 (not new in this release)
- The Cuphead D3D11 \`IDXGISwapChain::ResizeTarget(0, 0)\` fix and the sRGB blit fix are already in \`v0.2.52.0\`. \`src/host/swapchain.cpp\` did not change in this range, and \`bridge_d3d.cpp\` changed only for \`DwmGetCompositionTimingInfo\`. \`docs/known-issues.md\` still lists the Cuphead fixes as **pending on-console re-proof on Xbox Series S**.

---

## Audio & Media

- **5 GB memory-budget governor: active eviction** (\`4b91f90\`, \`src/trt/bridge_membudget.cpp\`, \`src/trt/bridge_mem.cpp\`, \`tests/test_membudget.cpp\`):
  - A thread-safe, reentrancy-guarded registry of pressure callbacks. The callbacks fire at 80% and 90% of the budget, and at 100% as a one-shot retry before a commit is refused.
  - Clean mapped views are evicted least-recently-used first under pressure.
  - Callbacks use \`try_to_lock\`, so a charge made while \`MapViewOfFile\` holds the memory lock cannot deadlock.
  - The default budget is 5120 MB, which can be overridden with \`TRT_MEM_BUDGET_MB\`.
- **FMOD Studio decoded-PCM cache eviction** (\`056a79e\`, \`src/trt/bridge_fmod_studio.cpp/.h\`):
  - Under 80% pressure the cache is trimmed to half, under 90% to a quarter, and at 100% it is emptied.
  - Only entries that nothing else references (\`use_count() == 1\`) are removed, oldest first, so playing voices are not affected.
  - \`third_party/mono-bridges/door-gen.py\` now skips these internal helpers, which fixes the mono/Celeste stage of \`tools/build-test.sh\` (\`8bf981a\`).
- **\`fsb_decode\` configuration tests** (\`c7437be\`, \`tests/test_settings.cpp\`): cover the default-off console gate, the INI round trip and the per-title \`tiramisu.profile.ini\` override. \`fsb_decode\` stays **off by default**.
- **XAudio2** (\`26f3456\`, \`a929253\`):
  - Channel, output-matrix, filter and effects state.
  - Channel matrices are applied when mixing.
  - Source formats and effect chains are validated.
  - The guest audio fixture exercises this path.
- **WINMM MIDI streams** (\`10109db\`): \`midiStream*\` runs over the virtual synth. This was added for Umineko.
- **ACM** (\`a2c1b26\` rescue snapshot): a use-after-free fix, and closing the same stream twice is refused with \`MMSYSERR_INVALHANDLE\` instead of being ignored.

### Carried over from v0.2.52.0 (not new in this release)
- The \`stb_vorbis_info\` ABI overflow fix for Celeste FSB5 Vorbis, and the FADPCM, FSB5 and Wwise audio codec ports, were already in \`v0.2.52.0\`. \`src/trt/bridge_fmod.cpp\` did not change in this range, and no commit in the range touches \`max_frame_size\`. The Celeste audio item is still open pending on-device proof (see Known Issues).

---

## Compatibility, Win32 & Runtime

### Managed runtime (\`mscoree\`)
- **\`CorBindToRuntimeEx\`** (\`6b3bbed\`): implements the 6-argument stdcall ABI. It clears \`*ppv\` and returns \`CLR_E_SHIM_RUNTIME\` (\`0x80131700\`) deterministically, and logs the requested version, flavor and flags. Before, it landed on a generic named-failure function, which could leave garbage in the return register or unbalance a 32-bit stdcall stack.
- **\`_CorDllMain\`** (\`6b3bbed\`): logs the reason by name (\`DLL_PROCESS_ATTACH\`, \`DLL_PROCESS_DETACH\`, \`DLL_THREAD_ATTACH\`, \`DLL_THREAD_DETACH\`) along with the module name. The return values are unchanged: \`FALSE\` on process attach, \`TRUE\` otherwise.
- A real CLR for managed **DLLs** is still absent. \`docs/gap-worklist.md\` still lists \`mscoree.dll!_CorDllMain\` as named-silent for 61 titles.

### os-fallback API bridges (per-title repair runs)
| Commit | Titles named in the commit | Surface added |
|---|---|---|
| \`d5ff14b\` | Barro, PokeBrawl | USER32 DPI/menu/beep/affinity/\`WindowFromDC\`, \`K32GetPerformanceInfo\`, \`RoOriginateLanguageException\`, UIAutomation reserved value, \`SHLoadIndirectString\` alias |
| \`1a4a0f2\` | Unleashed | \`CoGetMalloc\`, \`CryptDecodeObjectEx\`, PFX |
| \`18d7a9f\` | Half-Life, TETR.IO | INI profile APIs, \`lstr*\`, \`LoadBitmap\`, \`RegEnumKeyW\`, \`ImageList_AddMasked\` |
| \`cdb48e0\` | Outlast | Flat Steam game-server accessors, \`D3DX10/11CheckVersion\`, \`InternetSetStatusCallbackA/W\`, \`IsBad*Ptr\`, \`IsDBCSLeadByte\`, \`__chkstk\`, \`TraceMessage\`, the MSVCR100-on-msvcrt residual CRT surface, a new \`msvcp100\` module |
| \`8474c7f\` | physps, Wrestling Empire | WINHTTP dynamic-load gap: path normalization, built-in fallback after a failed guest load, and \`winhttp\`/\`wininet\`/\`iphlpapi\`/\`dnsapi\`/\`secur32\` treated as KnownDLLs |
| \`10109db\` | Umineko, OMORI, Undertale | \`midiStream*\`, desktop/window station, psapi, dbghelp search path, \`CreateRemoteThread\`, \`GetComputerNameExW\`, \`QueryDosDeviceW\` and more |
| \`4b64796\` | Garry's Mod tools | \`Get/SetDlgItemInt\`, \`Begin/Defer/EndDeferWindowPos\`, accelerators, \`ModifyMenuA\` |
| \`3134f0e\` | Binding of Isaac | Absent CRT imports (\`msvcrt\` \`exception@@\`, \`istream>>ull\`, \`ostream<<ulong\`, \`_Xout_of_range\`) |
| \`1f4f9f4\` | Geometry Dash | \`istream\` manipulator mangling fix, font, console input and \`SetFileAttributesA\` |
| \`73cabe5\` | horizon-launcher | 13 os-fallback APIs, including \`DwmGetCompositionTimingInfo\` |
| \`d2026fa\` | Portal / Source tools | 70 APIs: GDI DC state, kernel32 ANSI twins and global atoms, USER32 dialog/MDI/\`LoadStringA\`, \`SHBrowseForFolderA\`, shlwapi path helpers, \`RegQueryValueA/W\`, oleaut32 DATE/\`LoadTypeLib\`/IFont ordinals |
| \`0448805\` | Super Fancy Pants | Regression lock for the SHLWAPI \`StrCmp\` family |

### PE32, CRT and loader
- **PE32 legacy CRT and serial VCOMP** (\`83a1f8f\`, \`9540dc2\`): routes these imports through guest traps and checks scanner destinations. PE32 constructors are bound. The legacy CRT keeps the existing guest exception model. Wide formatting uses the shared ASCII-oriented engine, and serial VCOMP runs the whole range on one worker (\`docs/imports-052.md\`).
- **172-request routing audit** (\`d64daf3\`, \`b785c70\`, \`tests/imports-052.tsv\`, \`docs/imports-052.md\`): checks every request against the loader routes. The set is 125 guest-x86, 1 guest-data, 9 serial-x86, 19 GL, 7 system-x64, 9 negative probes and 2 truncated names. These are routing checks, not 172 launch failures, and they do not certify call semantics.
- **PE32 stack bounds** (\`0afd4eb\`): bounds the PE32 stack range before commit in \`x86_run_pe32\`.
- **PE32 desktop imports** (\`37f51b0\`, \`7f3007c\`): routes reported desktop imports, tracks menus and window controls, and adds 88 lookup checks. i686 stack slots are derived from the import libraries.
- **CRT** (\`3e74dbc\`): binds PE64 \`ctype\` lowercase and the MSVCP140_2 three-axis float norm.
- **Stub routes** (\`a269795\`, \`036a21b\`): USER32 \`GetInputState\` is exposed, and stub routes are distinguished in the requested-import audit. \`wldap32.dll\` is bound as a fail-visible STUB, because sekiro.exe imports 16 LDAP ordinals and no LDAP server exists on a console.

### Win32 core
- **Registry** (\`7307512\`, \`1dfe96a\`, \`d4da7f8\`): corrects registry call layouts, fixes \`RegGetValue\`/\`RegEnumValue\` layouts, counts, error handling and value privacy, and handles sign-extended registry handles.
- **Security** (\`f122132\`, \`0008c7a\`): honors packed privilege entries and SID bounds. \`api-ms-win-security-base\` maps to advapi32, with real token privilege state and a LUID table.
- **USER32** (\`43422d9\`): carries control IDs and exposes ANSI directory removal. User32 UTF-16 handling was converted off 32-bit \`wchar_t\` (\`a2c1b26\`).

### Runtime and host (brown-merge port, \`036a21b\`, with \`fc01c0b\`)
- **Demand-commit** for large anonymous allocations (16 MB and up), which pre-commits the first 2 MB.
- **Crash diagnostics:** MSVC C++ exception type names and \`what()\` messages are decoded, with every dereference guarded so a wild pointer fails visibly. \`MS_VC_EXCEPTION\` thread-naming exceptions are recognized as not being faults.
- **Locales:** accepts the full Windows codepage list, and fills the lead-byte ranges for DBCS codepages such as Shift-JIS.
- **VFS:** \`game:\` and \`ms-appx:\` paths are mapped onto \`Z:\`.
- **Steam:** the \`steam_api64.dll\` \`DllMain\` entry call is skipped as a hang workaround, and it is logged loudly. A watchdog traces any other DLL entry call that is still running after 2, 4 or 6 seconds.
- **\`wldap32.dll\`** stub route (see above).
- **Host build hardening** (\`tools/build-host.sh\`): patches the MSVC STL atomic sync loader to avoid an Xbox AppContainer crash. The build prints a warning if the signature is not found.
- **FNA diagnostics** (\`third_party/fna/Tiramisu_FNAPlatform.cs\`): writes startup, poll and key marker files and input log lines for Mono guests.
- Per-launch cleanup resets thunk launch counts, activation contexts and ESRAM state. The first fallback call during Play is snapshotted for telemetry (\`fc01c0b\`).

### Disc images
- **Same mounted image for overlays and the loader** (\`5acdcff\`): disc overlays and the loader use the same mounted image. Materialized disc files are cached per image (write time and size), and the content root follows the executable's directory inside the disc. A disc image that cannot be read fails with "Could not read the selected disc image".
- **Mod overlays on mounted launches:** the synthesizer re-resolves a mod-replaced executable when mods are armed.
- **Gate** (\`94a9dc2\`): generated disc-image fixtures are isolated per invocation.
- ISO/CUE discovery itself was already in \`v0.2.52.0\`.

### Networking
- **HTTPS over the OS TLS stack** (\`fd3cb20\`, \`79e8cb1\`): WinHTTP/WinINet HTTPS is re-issued through WinRT \`Windows.Web.Http\` on the UWP host (Schannel, OS certificate validation, no automatic redirects) and through WinHTTP on desktop. The Linux harness returns an honest \`E_TLS\`. Secure proxy CONNECT returns a named error.
- **Bounded reads** (\`71a2564\`): response reads are bounded, incomplete messages are rejected, and transport errors are propagated.

### Carried over from v0.2.52.0 (not new in this release)
- The VFS case-insensitive fallback (\`trt_vfs_resolve_case_insensitive\`) and the universal stub fallback for unknown DLLs and missing symbols were already present in \`v0.2.52.0\`. The EOS and Galaxy fallback bridges were integrated earlier (see the 0.2.5.0 changelog). No commit in this range adds EOS or Galaxy support.

---

## Launcher, Settings, Telemetry & Build/Sanitizer Gates

### Launcher and settings
- **\`auto_launch\`** (\`036a21b\`, restored in \`2c598c9\`): \`auto_launch=<game>\` in \`settings.ini\` queues that title once startup reaches the shelf. \`2c598c9\` restored the settings member and parser that the brown-merge port had dropped, which had broken the build.
- **Zero-frame running markers** (\`f4219e1\`): retired, and confirmed mapping failures are explained.
- **PE32 stops** (\`b3d19d6\`): the launcher reports PE32 interpreter stops and keeps the instruction address. Failure messages now explain fixed-base mapping failures (\`NO_BASE\`), section bounds errors (\`SECTION_BOUNDS\`) and 32-bit engine stops, and say that exit code 127 alone cannot identify a missing file or function.
- **Launch composition docs** (\`e6ee2aa\`): documents launch composition and game-needs feed recovery.

### Telemetry
- **Priority fault telemetry** (\`0008c7a\`): up to 6 fault frames are recorded as priority events (\`fault:<code>:<mod>+<off>\`), so launch records for the invalid-handle, Mono and x86 host-fault clusters name the caller chain.
- **Family retention** (\`2ae3879\`): distinct diagnostic families are kept across bursts of fault frames. Ordinary \`api:\` noise is evicted first.
- **Field contract and loader detail** (\`d4da7f8\`): documents the telemetry field contract, records x86 \`exit_gpa\`, and includes loader \`FAIL\` detail such as \`NO_BASE\`.
- **Version alignment** (\`c7437be\`, \`2147afd\`): the telemetry fallback app version, the host comment and the README match the \`0.2.54.0\` candidate in \`package/AppxManifest.xml\`.

### Build and sanitizer gates
- **Sanitizer gates** (\`a2c1b26\`): \`tools/sanitize-gate.sh\` and \`tools/tsan-gate.sh\` now cover a much larger suite list, with per-suite guest arguments and extra sources. \`docs/known-issues.md\` records 78 offline suites ASan/UBSan-clean and 77 TSan-clean, with the documented skips (\`test_guest_eh\` under ASan/TSan, \`test_wave1\` under TSan).
- **\`test_d3d.cpp\` designators:** the four C99 array designator fixtures are fixed, with zero \`-Wc99-designator\` warnings (\`docs/known-issues.md\`).
- **\`TRT_JOBS\`** (\`68ad753\`): honored in the FAudio and FNA3D sub-builds.
- **Determinism** (\`2bcfa16\`, \`281b5cc\`): see TFX above.
- **Test compile fix** (\`4242a09\`): \`char16\` literals cast to \`u16\` in the wineport USER32 test.

### Version
- \`97560ab\` prepared the offline candidate \`0.2.53.0\`, and \`25ff099\` reserved \`0.2.54.0\` as the next offline compatibility candidate. The manifest now reads \`0.2.54.0\`.

---

## Known Issues & Hardware Verification Notes

These follow the honesty contract in \`docs/known-issues.md\`: nothing is listed as fixed without a measured artifact or a gate pass, and offline results are not console proof.

- **Celeste v1.4.0.0 audio is silent on console. The root cause is fixed offline, pending on-device re-proof.** FSB5 Vorbis decode stays **off by default** (\`fsb_decode = false\`) until a hardware run confirms \`fsb_decode=1\` works cleanly on Xbox Series S. It can be enabled per title through \`tiramisu.profile.ini\`.
- **Cuphead D3D11 \`ResizeTarget(0, 0)\` and sRGB blit fixes** (from \`v0.2.52.0\`) are pending on-console re-proof on Xbox Series S.
- **Hardware verification note:** Offline verification gates (`build-test.sh`, 80-suite ASan/UBSan `sanitize-gate.sh`, and `title-matrix.py --check`) are 100% green and MSIX packages are built and signed; live Xbox Series S smoke re-verification of `v0.2.54.0` remains pending on console hardware.
- **Xbox One / One S / One X:** untested on hardware. Only offline profile gates exist.
- **ARM64 guests** are refused. This is the current guest-architecture wall. PE32 is still experimental, and no 32-bit title has a console completion artifact yet.
- **Xbox GDK / GameOS packages** are console packages, not Win32 desktop games, and are flagged as unsupported.
- **D3D12** execution beyond the triangle gate is unverified for real game draw paths and on hardware.
- **Video decode** is unimplemented. Built-in Bink/MF paths skip cutscenes without soft-locking, but decoded frames need a game-shipped native DLL.
- **Managed DLLs** cannot be initialized because there is no CLR in the guest. Managed executables run under Mono.
- **Factorio** is untested on console.
- **Performance profiling** has no baseline measurements and needs real hardware.
- **Crash reporting:** local crash bundles exist. Network POST is plan-only until a maintainer endpoint is set up.
- **Kernel anti-cheat** (EasyAntiCheat/BattlEye/Vanguard) is unsupported by contract.

---

## Hardening, Bink 2, Sanitizer & Gate Improvements Merged for Release

All remaining hardening, Bink 2, sanitizer, and test-gate workstreams landed on `master` prior to tagging `v0.2.54.0`:

| Commit | Area | Summary of Improvements & Fixes |
|---|---|---|
| `4805052` | Sanitizer / UB | Fixed UB caught by ASan/UBSan in guest audio (`IXAudio2::CreateSourceVoice` slot-5 pointer signature), DirectInput `DIPROP_RANGE` 64-bit remap, `GetPrivateProfileStringW` empty-vector `memcpy` guard, and unaligned UTF-16 reads in shell PIDLs, `bridge_thread`, and `test_reg`. |
| `014e54a` | Mono Bridges | Linked `bridge_membudget` into `libfmod-real.so` and shimmed its host services so FMOD Studio decoded-PCM cache pressure eviction links cleanly under Mono. |
| `4fcfce5` | Sanitize Gate | Relinked the `/FIXED` guest outside the ASan shadow (`0x200000000000`), enabled the full `0x3fff` audio mask in `test_stage5`, and pinned `LP_NUM_THREADS=1` in `test_d3d` for deterministic optical flow. |
| `60070a1` | Bink 2 | Implemented `bink2w64.dll!BinkGetFrameBuffersInfo` (216-byte x64 `BINKFRAMEBUFFERS`, 4:2:0 Y/cR/cB + `BINKALPHA`, registered-set re-query) and `BinkGetRealtime` (56-byte `BINKREALTIME`, fixing the old stub's 8-byte OOB write). Both classified `TRT_IMPL_REAL`; added 38-check `tests/test_bink_gap.cpp`. |
| `9463172` | D3D12 | 12 bridge hardening fixes: live command-list registry in `ExecuteCommandLists`, real 9-slot `ID3D12QueryHeap` (`GetDesc` + QI), `ID3D12Heap` QI, `Map(NULL)` `E_INVALIDARG`, `ResourceBarrier` validation, live-fence registry for Queue `Signal`/`Wait`, blocking `SetEventOnCompletion(val, NULL)`, overlapping `CopyDescriptors`/`CopyDescriptorsSimple` memmove semantics, `CheckFeatureSupport(FEATURE_LEVELS)` buffer-size guard, `GetCopyableFootprints` mip >= 32 shift guard, root-signature deserializer DXBC chunk-table bounds check, and `MIRROR_ONCE` static sampler support. Added 40-check `tests/test_d3d12_harden.cpp`. |
| `55139ab` | Audio / Codecs | Hardened FMOD/ACM/codec bridges: integer slot-alignment handle validation in `bridge_fmod`, 64-bit WAV chunk bounds, >8-channel rejection, 20M-frame Ogg cap, frame-interleaved multichannel IMA ADPCM decoding in `acm_codec`, float NaN-to-silence clamping, zero-channel/rate rejection, 64-bit saturating stream-size math, and `INT_MAX` Ogg buffer guard. |
| `8a84892` | VFS / ISO / UDF | Overflow-safe `rd_sector`; ISO9660 record bounds, cycle & depth-64 cap, Rock Ridge `NM` support; UDF `short_ad`/`long_ad`/embedded ICB handling with partition-relative block math and FID bounds; path-traversal protection in `trt_iso_extract_dir`; UTF-8 BOM & long-line CUE parsing; and `trt_vfs_resolve_case_insensitive` path handling fixes. |
| `d8157b6` | PE32 / x86 | Hardened `x86_32.cpp` (ModRM/LEAVE/moffs fault reporting, ADD/INC/DEC/8-bit flags, 32-bit `TEST 0x85`, all 16 `Jcc` conditions, `MOVSX`/`MOVZX` width masking, `DIV`/`IDIV` `#DE` + signed `IMUL`, `ADC`/`SBB`, flag ops, `CBW`/`CWDE`/`CWD`/`CDQ`, `REP` string ops), `x86_exec.cpp` (8-bit `DIV`/`IDIV` `AH` remainder, `#DE` SEH/stop, `66`-prefixed word string ops, safe 8-bit shifts), and `x86_image.cpp` (explicit stop/naming on missing imports and unreadable return addresses). |
| `1fcbfee` | Host UI / Launcher | Saturating INI/env integer parser (replaces `atoi`), newline-injection filter on env overrides, 1 MiB `settings.ini` cap, overflow-safe `crash_report` index parsing, single-path-component validation and saturating size on `update_check` assets, and `TIRAMISU_UWP_HOST` guard on `webxfer` helpers. |
| `641f42a` | OpenGL / D3DX9 / GDI / GDI+ | OpenGL PBO offset/remaining-bytes checks (`GL_INVALID_OPERATION`), overflow-safe buffer range checks, `GL_OUT_OF_MEMORY` on `glBufferData` OOM, NULL array checks on draw calls, negative unpack skip clamp; D3DX9 1024-element `D3DXFVFFromDeclarator` cap and OOM cleanup; GDI `INT_MIN` bitmap height and saturating viewport translation; GDI+ NaN/Inf `f2i`, NULL pointer checks, and narrow-stride rejection. |
| `93f8b64` | Docs | Initial `v0.2.54.0` release notes and change map. |
| `cfc241f` | Test Gates | Wired `test_bink_gap` and `test_d3d12_harden` into `tools/build-test.sh` and `tools/sanitize-gate.sh`. |
| `a56f0e5` | D3D12 Tests | Fixed 2-subresource stack array sizing in `tests/test_d3d12_harden.cpp` caught by ASan. |

---

## Verified Offline Test Gate Results

All three offline verification gates passed cleanly on the release commit prior to packaging:

- **Full build & test gate (`tools/build-test.sh`)**: **PASS** (`BT_RC=0`, zero failures, including `test_bink_gap` and `test_d3d12_harden`).
- **ASan + UBSan sanitizer gate (`tools/sanitize-gate.sh`)**: **80 / 80 suites sanitizer-clean** (`SANITIZE-GATE: ALL CLEAN`, `SAN_RC=0`).
- **Title matrix check (`python3 tools/title-matrix.py --check`)**: **PASS** (`5 rows, all evidence present`, `TM_RC=0`).

---

## Upgrading & Sideloading Notes (Certificates)

`v0.2.54.0` is signed with freshly generated self-signed certificates:
- **Standard build**: install `Tiramisu.msix` and trust `dev.cer`.
- **KBM / hardware-mouse experiment**: install `Tiramisu-EdgeSpoof.msix` and trust `edge-dev.cer`.

If you are upgrading from `v0.2.52.0` on Xbox Dev Mode, trust the newly included `.cer` file first (or uninstall the prior `v0.2.52.0` package if Device Portal reports a publisher/certificate mismatch) before sideloading `v0.2.54.0`.

---

## Appendix: Commits Since v0.2.52.0 (78 code/doc commits + final docs commit, oldest first)

\`\`\`
d5ff14b repair run86: bridge os-fallback APIs (Barro 22 / PokeBrawl telemetry)
1a4a0f2 repair run87: bridge Unleashed os-fallback APIs (CoGetMalloc, CryptDecodeObjectEx, PFX)
18d7a9f repair run95: bridge Half-Life/TETR.IO os-fallback APIs (INI profile, lstr, LoadBitmap, RegEnumKeyW, ImageList_AddMasked)
cdb48e0 repair run96: bridge Outlast Steam/D3DX11/wininet + MSVCR100-on-msvcrt surface
8474c7f repair run98: WINHTTP dynamic-load gap (KnownDLL fallback + path normalization)
0448805 repair run101: regression-lock SHLWAPI StrCmp family (Super Fancy Pants os-fallback, pre-fix 0.2.51.0)
10109db repair run102: bridge Umineko/OMORI/Undertale os-fallback APIs (midiStream, desktop, psapi, dbghelp)
4b64796 repair run105: bridge Garry's Mod tool USER32 os-fallback APIs (dlg int, defer pos, accelerators, ModifyMenu)
3134f0e repair run107: bridge Binding of Isaac absent CRT imports (msvcrt exception@@, istream>>ull, ostream<<ulong, _Xout_of_range)
1f4f9f4 repair run108: fix Geometry Dash istream manipulator mangling, bridge font/console-input/SetFileAttributesA surface
73cabe5 repair run111: bridge horizon-launcher os-fallback surface (13 APIs)
d4da7f8 audit: telemetry field contract, x86 exit_gpa, loader FAIL detail, registry sign-extended handles, TraceMessage cdecl
4b91f90 membudget: wire 80%/90%/100% pressure eviction callbacks and LRU clean-view trim
6b3bbed mscoree: implement ABI-safe CorBindToRuntimeEx and _CorDllMain reason diagnostics
46fc8c1 d3d8/d3d9: implement stateful device getters/setters for material, lights, clip, TSS/sampler, palette, and gamma ramp
c7437be telemetry/settings: align fallback app version with manifest and add fsb_decode config tests
a2c1b26 rescue: Dec 6 offline reliability dirty tree snapshot
4242a09 fix(wineport test): cast char16 literals to u16 for CreateWindowExW surface
d2026fa repair run113: bridge Portal/Source-tools os-fallback surface (70 APIs)
0008c7a doall: priority fault telemetry, boolean GDI/GDI+ clipping, security-base contract
fd3cb20 doall: HTTPS via OS TLS, GDI+ dash/gradient/matrix, D3DX9 filter/load/save
26f3456 doall: XAudio2 channel/matrix/filter/effects state, SSPI function table
c073ba8 doall: D3DX9 CompileShader through host D3DCompile (real DX9 bytecode+CTAB)
79e8cb1 doall: guard TLS helpers to Windows (Linux unused-function)
6009637 doall: WEBFISHING FBO EXT surface + real glBlitFramebuffer color copy
3f50729 OpenGL: complete immediate coordinates and PE32 ABI, validate framebuffer transfers
f122132 Win32: honor packed privilege entries and SID bounds, query undrawn DC clips
3e74dbc CRT: bind PE64 ctype lowercase and MSVCP140_2 three-axis float norm
2ae3879 Telemetry: retain distinct diagnostic families across bursts of fault frames
f4219e1 Launcher: retire zero-frame running markers and explain confirmed mapping failures
71a2564 HTTPS: bound response reads, reject incomplete messages and propagate transport errors
94a9dc2 Gate: isolate generated disc-image fixtures per invocation
b3d19d6 Launcher: report PE32 interpreter stops and preserve the instruction address
7307512 Win32: correct registry call layouts, protect PE32 handle slots and bound descriptor copies
43422d9 USER32: draw rectangular edges, focus and measured text, carry control IDs and expose ANSI directory removal
1dfe96a Registry: fix RegGetValue and RegEnumValue layouts, counts, error handling and value privacy
68ad753 Build: honor TRT_JOBS in the FAudio and FNA3D sub-builds
37f51b0 PE32: route reported desktop imports, track menus and window controls, add 88 lookup checks
7f3007c Conformance: audit late desktop registrations and derive i686 stack slots from import libraries
00afebd OpenGL: route integer fixed-function state and validate texture residency across PE32
97560ab Prepare offline candidate 0.2.53.0
8f9c819 GDI+: preserve pattern phase and half-open gaps on clipped dashed lines
d96cb5c D3DX9: emit real SM2 assembly tokens and reject unavailable or invalid compilation
a929253 XAudio2: mix channel matrices and validate source formats and effects
a269795 USER32: expose GetInputState and distinguish stub routes in requested import audit
8fafd34 D3DX: route image, mesh and effect files through mounted guest drives, isolate round trips
5604fb3 D3DX9: exercise compiler blob validation and ownership through the exported function
25ff099 Reserve 0.2.54.0 for the next offline compatibility candidate
83a1f8f Route PE32 legacy CRT and serial VCOMP imports through guest traps and check scanner destinations
dfe3867 Implement legacy OpenGL selection and feedback for immediate primitives and bind state calls
d64daf3 Check all 172 historic requests against loader routes and keep guest CRT ownership intact
b785c70 Write machine-readable routing results and document compatibility limits
9540dc2 Exercise full stream spellings separately from truncated telemetry and bind PE32 constructors
e6ee2aa Document launch composition and feed recovery
5acdcff Keep disc overlays and the loader on the same mounted image
0afd4eb fix(x86): bound PE32 stack range before commit
fc01c0b rescue: rescue/runtime-handoff-source-dec17 dirty snapshot (detached base, pre-wiring preservation)
036a21b port(brown-merge): integrate brown-merge runtime/host fixes with clean wiring
056a79e fmod-studio: wire decoded PCM cache pressure eviction to memory-budget governor
2147afd version: align telemetry fallback, host comment, and README with 0.2.54.0 candidate
c85b308 docs: add updated 0.2.54.0 release change map and draft release notes
2bcfa16 build-test: pin Lavapipe to LP_NUM_THREADS=1 for deterministic test_d3d optical flow
2c598c9 settings: restore auto_launch field, INI parsing, and startup queue lost in brown-merge
281b5cc test_d3d: run live TFX pacing checks at SCHED_FIFO to exclude host scheduler jitter
8bf981a mono-bridges: skip internal FMOD Studio PCM-cache helpers in door generation
4805052 sanitizer: fix UB caught by the ASan/UBSan gate in guest audio, dinput, profile strings, shell PIDLs, UTF-16 conversion
014e54a mono-bridges: link bridge_membudget into libfmod-real.so and shim its host services
4fcfce5 sanitize-gate: fixed-base guest outside the ASan shadow, full stage5 audio mask, single-thread Lavapipe for test_d3d
60070a1 bink2: implement BinkGetFrameBuffersInfo and BinkGetRealtime against the SDK structs
9463172 d3d12: harden bridge against crash and bounds edge cases
55139ab audio: harden FMOD/ACM/codec bridges against malformed input
8a84892 vfs/iso: harden ISO9660/UDF/cue parsing and case-insensitive path resolution
d8157b6 pe32/x86: harden interpreter bounds, flags, divides, string ops, and missing-import stops
1fcbfee host-ui: harden settings, crash reports, update assets, and webxfer build
641f42a bridges: harden OpenGL, D3DX9, GDI and GDI+ against malformed guest input
93f8b64 docs: v0.2.54.0 release notes with opening note, verified change list, and late-commit placeholder
cfc241f tests: wire test_bink_gap and test_d3d12_harden into build-test and sanitize-gate
a56f0e5 test_d3d12_harden: pass 2-element arrays for 2-subresource GetCopyableFootprints1 call
\`\`\`
