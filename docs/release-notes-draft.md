# Tiramisu v0.2.54.0 — draft release notes

> DRAFT. Not tagged or published yet. Follows latest published release `v0.2.52.0`.

## Highlights

- **Active 5 GB memory-budget eviction.** Added a pressure callback governor firing at 80%, 90%, and 100% pre-refusal retry, automatically evicting clean LRU mapped views and unused FMOD Studio decoded PCM cache entries without disturbing playing voices.
- **Broad PE32, Win32, Registry, and CRT compatibility.** Bridged 70+ Portal/Source-tools fallback APIs, routed PE32 legacy CRT and serial VCOMP imports through guest traps, verified all 172 historic requested imports, hardened `RegGetValue`/`RegEnumValue`, bounded PE32 stack commits, and integrated the `brown-merge` runtime/host wiring fixes.
- **Graphics & audio improvements.** Replaced D3D8/D3D9 device state stubs with stateful getters/setters, wired D3DX9 shader compilation through host `D3DCompile` with SM2 assembly tokens, expanded OpenGL FBO/selection/feedback/PE32 ABI support, fixed GDI+ clipped dashed lines, and added XAudio2 channel matrix mixing and format/effect validation.
- **Managed runtime (`mscoree`) & diagnostics.** Fixed `CorBindToRuntimeEx` 6-arg stdcall ABI safety and added `_CorDllMain` reason diagnostics; retained distinct fault families in telemetry bursts and improved PE32 stop reporting.
- **Version hygiene.** Aligned `package/AppxManifest.xml`, `src/host/telemetry.cpp`, and `README.md` cleanly for the `0.2.54.0` candidate.

## Known pre-release notes

- `fsb_decode` remains off by default until live Xbox Series S audio verification completes (can be enabled per-title via `tiramisu.profile.ini`).
- Release packaging and Xbox Series S hardware verification remain to be run before tagging `v0.2.54.0`.
