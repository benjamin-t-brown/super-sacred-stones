# PlayStation Vita packaging

`packaging/vita/fe8_vita.ld` is the linker fragment used by the `FE8_HOST=vita`
target. The game's default data/BSS is compiled with `-fdata-sections` and
gathered into `fe8_data`/`fe8_bss` so the port's soft reset and save-state code
sees the same section bounds as on Unix. The input patterns are restricted to
`libfe8_game.a` archive members (`*libfe8_game.a:*(.data.*)`,
`*libfe8_game.a:*(.bss.*)`, `*libfe8_game.a:*(COMMON)`); `fe8_port`, the Vita
host and newlib/libc keep their ordinary `.data`/`.bss` state outside the game
reset ranges. The four `.fe8_banim_sheet_a..d` input sections stay at the start
of `.fe8_bss` in that order.

The GBA regions are ordinary aligned ELF sections generated into
`gen/abs_symbols.S`; game symbols are linker-relative aliases into those
sections. The generated `fe8.vpk` uses Title ID `FE8GMEU01` (EU) or
`FE8GMUS01` (US).

The Vita target builds the shared SDL3 frontend (`port/src/host_sdl.c`,
`port/src/config.c` and `port/src/menu.cpp`) and Dear ImGui. SDL3 is fetched
from the tag in `FE8_SDL3_TAG` (`release-3.4.18`, which includes the upstream
PS Vita backend) and linked statically with the VitaSDK toolchain. The Vita
host runs fullscreen at 960x544 with the native SceAudio/GXM SDL backends and
the desktop options menu (save states, video/audio/controls), usable with the
gamepad or front-touchscreen taps like the in-game touch pad. The only
Vita-specific host behaviour is the data directory, the missing-ROM error
screen and the opt-in test hooks below.

Runtime data is read from and written to `ux0:data/super-sacred-stones/`:

- `fe8_eu.gba` or `fe8_us.gba` (region-matched ROM; missing ROMs show a
  friendly error screen with this path and the expected SHA-1)
- `fe8_eu.sav` or `fe8_us.sav` (region-specific cartridge save)
- `settings.ini` (shared SDL frontend settings; created with defaults on first
  run, with `skip_intro = true` so boot goes straight to the save menu)
- `fe8_eu.log` or `fe8_us.log` (region-specific boot log; bounded to 128 KiB
  with a single `.old` rotation backup)

## Opt-in test build

Release builds (`FE8_VITA_TEST=OFF`, the default) ignore `input.txt` and
`warp.txt` and never write PPM frame dumps. Build test hooks separately so the
release VPK never contains them:

```sh
cmake -S . -B build-vita-test-eu -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="${VITASDK:-C:/progs/vitasdk}/share/vita.toolchain.cmake" \
  -DFE8_HOST=vita -DFE8_REGION=eu -DFE8_VITA_TEST=ON
cmake --build build-vita-test-eu
```

In a `FE8_VITA_TEST=ON` build, ignored VitaFS files under
`ux0:data/super-sacred-stones/` enable repeatable captures:

- `input.txt` holds scripted controller steps (`wait N`, `press KEYS [N]`,
  `tap KEYS [N]`, `#` comments) injected through the same `Port_HostPollKeys`
  path as SceCtrl, with up to 96 automated frame dumps
  (`frame_<region>_NNN.ppm`). An optional `snapshot START END STEP` line
  schedules additional dumps at frames in that inclusive range (step-aligned,
  sharing the 96-dump limit) without consuming a controller segment. Malformed
  lines, files over 16 KiB, and scripts over 128 segments are reported in the
  log instead of silently truncating.
- `warp.txt` holds a chapter number and provides the same chapter warp as
  desktop `FE8_WARP`; malformed or truncated contents are logged and ignored.

## Link layout checks

Run these from the repository root against the current EU ELF:

```sh
ELF=build-vita-eu/fe8_vita
VITA_BIN="${VITASDK:-C:/progs/vitasdk}/bin"

# 1. Section bounds: game data/BSS, separate port state, and ordinary data/BSS.
"$VITA_BIN/arm-vita-eabi-readelf" -SW "$ELF" |
  grep -E '\.fe8_(data|state|bss)|(^| )\.data |(^| )\.bss '

# 2. Game bounds and the ordered sheet buffers inside .fe8_bss.
"$VITA_BIN/arm-vita-eabi-nm" -nS "$ELF" |
  grep -E '__start_fe8_|__stop_fe8_|gBanimLeftImgSheetBuf|gEkrKakudaiSomeBufLeft|gBanimRightImgSheetBuf|gEkrKakudaiSomeBufRight'

# 3. Representative game globals covered by the fake-reset/save-state ranges.
"$VITA_BIN/arm-vita-eabi-nm" -nS "$ELF" |
  grep -E ' (ProcScr_MuHitFlash|sMoveX|gBanimDoneFlag|gBanimText|gPortWideOamTag|gMPlayMemAccArea)$'

# 4. Newlib/port/host state must have addresses outside __start_fe8_data..__stop_fe8_data
#    and __start_fe8_bss..__stop_fe8_bss (compare section indexes and addresses).
"$VITA_BIN/arm-vita-eabi-readelf" -sW "$ELF" |
  grep -E ' (_impure_ptr|_global_impure_ptr|__malloc_sbrk_base|__malloc_trim_threshold|__malloc_av_|environ|reent_list|_newlib_malloc_mutex|__malloc_current_mallinfo|__malloc_max_total_mem|__malloc_max_sbrked_mem|__malloc_top_pad|sChannels|sApu|sFb|sQuit|sWide|mode1_default_vram)$'
```

Expected: `.fe8_data` and `.fe8_bss` contain only `libfe8_game.a` inputs;
the four sheet symbols are `0x1000` apart in `a,b,c,d` order starting at
`__start_fe8_bss`; representative game globals fall between the matching
`__start_fe8_*`/`__stop_fe8_*` pair; newlib's `reent_list` and malloc/impure
state are in ordinary `.bss`/`.data` (or `.rodata` for `_global_impure_ptr`)
after or before the game bounds; `fe8_port`'s `sChannels`/`sApu` stay in the
separate `fe8_state` snapshot section, and other port/host statics stay in
ordinary `.bss`.
