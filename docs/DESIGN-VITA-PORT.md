# Native PlayStation Vita port

Build the existing native engine with VitaSDK for ARMv7. The first deliverable is a VPK that installs and proves the memory layout, with separate milestones for running the engine and verifying it on hardware. Players provide the region-matched ROM at runtime.

## Memory and ROM data

The Windows and Unix ports link RAM and ROM symbols to GBA bus addresses. On Vita, use ordinary Vita virtual memory and retain the original addresses as data identifiers. A 32-bit native pointer fits in the engine's 32-bit fields, but ROM pointers encoded at addresses such as `0x08xxxxxx` still need translation. The existing `GBA_GET` macro currently casts that value directly, while `GBA_FUNC` dispatches through `Port_GbaFunc`.

- First prove in a standalone VitaSDK target that a region symbol plus an offset survives ELF linking and SELF conversion. Exercise aliases referenced from both code and initialized pointer data. Define the backing memory in aligned ELF sections if the toolchain preserves those relocations. Ordinary allocations remain an option for buffers that have no static aliases.
- For the game target, generate section-relative aliases for ROM and RAM symbols using the existing symbol lists. Preserve the original bus addresses in the function and procedure dispatch keys. Audit ranges, sizes, weak overrides and section bounds when linking the full engine.
- Translate raw GBA data pointers at typed boundaries, starting with `GBA_GET`. Preserve null, native pointers and scalar encodings. Audit direct casts in the animation, event, audio and DMA paths. A ROM-wide search and replacement would also modify scalar values, compressed payloads and GBA function identifiers.
- Check ARM AAPCS struct layouts and alignment, ELF reset/snapshot section bounds, BIOS emulation and compiler assumptions. Verify the ROM hash before interpreting its contents. Budget 32 MiB for the ROM plus roughly 5 MiB for two aligned 960×544 32-bit framebuffers. Measure actual heap and stack use on hardware.

The development PC's VitaSDK GCC 15.2 built the existing EU `fe8_game` archive with legacy callback type diagnostics demoted for the experiment. This demonstrates source compilation only. GCC also ignores the Clang section pragmas in `include/port/native.h`. The Vita link must collect game data and BSS explicitly or use a compiler that implements those pragmas. Verify the resulting section bounds using the linked ELF and exercise soft reset on target.

The symbol lists for both regions fit within the existing memory ranges after applying the native-symbol exclusions and deduplicating names. The EU build has 15,435 ROM aliases and the US build has 15,342. Each has 181 non-ROM aliases. Generate and validate the complete alias set at build time.

The standalone probe passed in Vita3K, including initialized pointers, direct code references, and writes through both aliases. The static framebuffer returned `SCE_DISPLAY_ERROR_INVALID_ADDR` in that run. A separate diagnostic using `sceKernelAllocMemBlock` with `SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW` and a 960-pixel pitch returned success from `sceDisplaySetFrameBuf`. Use a CDRAM allocation with an aligned base for the game host. Physical Vita testing remains pending.

## Frontend and packaging

Use the existing software renderer with a native Vita host. Start with the `SceDisplay` framebuffer and `SceCtrl` buttons. Add `SceAudio` output and use the existing pacing code where applicable. Add front touch after D-pad and button play is verified. The SDK installed on the development PC supplies SDL2 as well, but the desktop frontend depends on SDL3 and ImGui. A small native host avoids importing that frontend's dependencies for initial bring-up.

Use the VitaSDK CMake toolchain and its SELF/VPK helpers. Install the VPK using VitaShell. Read region-matched ROMs from `ux0:data/super-sacred-stones/` and use separate save files per region. Start with centered 3:2 output, then verify the existing widescreen battle-map compositor at 960×544. The GBA view is 240×160, so a centered integer 3× baseline is 720×480.

## Completion checks

1. Cross-build the standalone probe and inspect its ELF symbols and relocations, SELF, and VPK contents. Confirm the same pointer checks execute on the target before relying on those aliases for the game.
2. Cross-build the game VPK and verify that it boots a verified ROM to the title screen. Exercise a map, save and reload, and test both invalid and missing ROM handling. Run existing Windows headless and SDL builds during integration.
3. Record the exact install and verification steps. Report emulator and physical hardware results separately.

References for the SDK interfaces and package format are available in the [VitaSDK samples](https://github.com/vitasdk/samples), [VitaSDK display reference](https://docs.vitasdk.org/group__SceDisplayUser.html), and [VitaSDK CMake helpers](https://github.com/vitasdk/vita-toolchain/blob/master/cmake_toolchain/vita.cmake).
