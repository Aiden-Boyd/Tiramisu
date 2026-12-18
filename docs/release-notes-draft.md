# Tiramisu v0.2.54.0 — draft release notes

> **Sorry this release took so long — it was a massive improvement, and I was waiting on additional hardware to test.**

> FINALIZED for **v0.2.54.0**. Follows `v0.2.52.0` (`3c0e0ad`). The full release notes are in [release-notes-v0.2.54.0.md](release-notes-v0.2.54.0.md) (79 commits total, all offline gates green: `build-test.sh`, 80/80 `sanitize-gate.sh`, and `title-matrix.py --check`).

## Highlights

- **Active 5 GB memory-budget eviction.** A pressure-callback governor fires at 80%, 90% and 100% (a one-shot retry before refusal). It evicts clean, least-recently-used mapped views and unused FMOD Studio decoded-PCM cache entries without touching playing voices.
- **Broad PE32, Win32, registry and CRT compatibility.** Bridges os-fallback APIs for Portal/Source tools (70 APIs) and many other titles, routes PE32 legacy CRT and serial VCOMP imports through guest traps, checks all 172 historic import requests against the loader routes, hardens \`RegGetValue\`/\`RegEnumValue\`, bounds PE32 stack commits, and integrates the brown-merge runtime/host fixes.
- **Graphics and audio improvements.** D3D8/D3D9 device state stubs are replaced with stateful getters and setters. D3DX9 shader compilation goes through the host \`D3DCompile\` and emits SM2 assembly tokens. OpenGL gains the FBO EXT surface, \`glBlitFramebuffer\`, selection/feedback and PE32 ABI work. GDI+ clipped dashed lines and gradients are fixed. XAudio2 gains channel-matrix mixing and format/effect validation.
- **Managed runtime (\`mscoree\`) and diagnostics.** \`CorBindToRuntimeEx\` is ABI-safe for its 6-argument stdcall, and \`_CorDllMain\` logs the reason by name. Distinct fault families survive telemetry bursts, and PE32 stops are reported clearly.
- **Launcher and settings.** \`auto_launch=<game>\` in \`settings.ini\` queues a title after startup reaches the shelf. Zero-frame "running" markers are retired.
- **Version hygiene.** \`package/AppxManifest.xml\`, \`src/host/telemetry.cpp\` and \`README.md\` are aligned on the \`0.2.54.0\` candidate.

## Not new in this release (already in v0.2.52.0)

The Celeste \`stb_vorbis_info\` ABI fix, the FADPCM/FSB5/Wwise codec ports, the Cuphead D3D11 \`ResizeTarget(0, 0)\` and sRGB blit fixes, the VFS case-insensitive fallback, ISO/CUE discovery, and the universal stub fallback were already in \`v0.2.52.0\`. No commit since then changes them.

## Known pre-release notes

- \`fsb_decode\` stays off by default until Celeste audio is verified live on Xbox Series S. It can be enabled per title through \`tiramisu.profile.ini\`.
- Release packaging and Xbox Series S hardware verification still need to run before \`v0.2.54.0\` is tagged.
- ARM64 guests and Xbox GDK/GameOS packages remain unsupported.

## Late swarm commits & upgrading

All 13 post-draft commits (sanitizer UB fixes, mono-bridges membudget linkage, Bink 2 `BinkGetFrameBuffersInfo`/`BinkGetRealtime`, D3D12/Audio/VFS-ISO/PE32/Host-UI/OpenGL-D3DX9-GDI hardening, and gate test wiring) are merged and documented in [release-notes-v0.2.54.0.md](release-notes-v0.2.54.0.md). Upgraders should trust the newly generated `dev.cer` / `edge-dev.cer` when sideloading.
