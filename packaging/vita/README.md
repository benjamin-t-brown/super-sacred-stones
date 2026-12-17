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
gamepad or front-touchscreen taps like the in-game touch pad. Widescreen
frames fill the 960x544 panel (when integer scaling is off) and all desktop
scale/filter settings are honoured; unit panel, threat indicators and map
battle stats use the shared renderer. The only Vita-specific host behaviour is
the data directory, the missing-ROM error screen, the controller menu/hotkey
combos below and the opt-in test hooks. Rumble calls are a no-op because the
PS Vita has no rumble motor.

### Controls and hotkeys

- Press **L + R + SELECT** on the controller to open the options menu (the
  desktop keyboard bindings and Select+Start menu binding stay unchanged;
  Select+Start also still works on Vita).
- In the menu, **D-pad / left stick** navigates, **Cross** activates, **Start**
  closes, and the front touchscreen works like a mouse (tap controls, drag the
  touch layout editor). Selecting a page moves controller focus into that page.
- Save the last used save-state slot with **L + R + Up**; load it with
  **L + R + Down**. Slots 1-4 and their thumbnails are also available in
  **Quick saves**, and the slot used is remembered for the combos.
- Fast forward uses its remappable gamepad binding (`fast_forward`, default
  R3); the Vita handheld has no clickable stick, so bind it to an available
  button or right-stick direction in **Controls** if needed. Both Hold and
  Toggle honour button and stick-direction bindings. Speed and Hold/Toggle
  are in **Sound and speed**.
- Skip intro follows `settings.ini` (`[game] skip_intro`, default `true`):
  turn off **Skip Startup Splashes** to see the startup splashes and EU
  language picker on the next launch or soft reset.

## Desktop parity checklist

Every desktop menu option, binding-dialog control and hotkey, with its Vita
status. "Works" means the same shared SDL3/ImGui code is active on Vita; N/A
entries explain the missing hardware or platform feature.

| Desktop menu option / control / hotkey | Vita status | Notes |
| --- | --- | --- |
| Resume | Works | Closes the menu; Start also closes. |
| Quick saves: slots 1-4 Save / Load | Works | Thumbnails, timestamps and status messages use the same files under `ux0:data/super-sacred-stones/`. Load is disabled for empty slots. |
| Quick saves hotkey slot tracking | Works | Menu Save/Load selects the slot used by the L+R+Up / L+R+Down combos. |
| Controls: keyboard binding buttons | N/A | Vita has no physical keyboard; the keyboard column is informational. |
| Controls: keyboard rebinding capture (Esc cancels) | N/A | No physical keyboard. |
| Controls: keyboard rebinding Delete to clear a binding | N/A | No physical keyboard. |
| Controls: gamepad binding buttons for A, B, Select, Start, Right, Left, Up, Down, R, L, Fast forward | Works | Touch/controller picks a row, then a button or stick direction is captured. |
| Controls: gamepad rebinding capture (button or stick direction, 5 s timeout) | Works | Capture dialog accepts a gamepad button or axis motion; the 5 s timeout cancels unattended gamepad capture. |
| Binding dialog: Cancel | Works | Touchscreen activates the shared Cancel button to cancel a pending keyboard or gamepad rebind. |
| Binding dialog: Clear | Works | Touchscreen activates the shared Clear button to clear a pending gamepad button/axis binding (and a keyboard binding with an external keyboard). |
| Controls: Stick dead zone | Works | Applies to the Vita analog sticks, external pads and fast-forward axis bindings. |
| Controls: Reset controls | Works | Restores the shared defaults. |
| Video: Fullscreen | N/A | The Vita host is always fullscreen at 960x544; the checkbox is hidden. |
| Video: Skip Startup Splashes | Works | Persists `[game] skip_intro`; applies next launch/soft reset. |
| Video: Integer scaling (even pixels) | Works | Whole-pixel multiples (3x at 960x544) with centred margins. |
| Video: Smooth filter (bilinear) | Works | Shared SDL texture scale mode. |
| Video: Effect: None / LCD / CRT | Works | Shared render-target mask; honours the same setting as desktop. |
| Video: Widescreen (Off / Auto / 16:10 / 16:9 / 2:1) | Works | Widescreen frames fill 960x544 when integer scaling is off; Off is centred 3:2. |
| Video: Widescreen unit panel | Works | Shared unit panel renderer, including names/stats/icons. |
| Video: Threat indicators | Works | Shared movement-selection overlay. |
| Video: Map battle stats | Works | Shared HIT/MT/CRT box and sidebar card during map-only battles. |
| Video: Vertical sync (VSync) | Works | Shared SDL renderer VSync setting. |
| Video: Match the game speed to the display | Works | Shared display-sync pacing and audio-ratio code (60 Hz on Vita). |
| Video: Blend frames | Works | Shared frame blending on high-refresh/unsupported-rate displays. |
| Video: smoothness status line | Works | Reports the current display rate and mode. |
| Sound and speed: Volume | Works | Shared SDL audio stream gain. |
| Sound and speed: Fast-forward Speed (x2-x10) | Works | Shared pacing code. |
| Sound and speed: Fast-forward Hold / Toggle | Works | Works with the remappable gamepad button or stick-direction binding. |
| Sound and speed: fast-forward key/gamepad binding hint | Works | Shows the current keyboard and gamepad bindings from `settings.ini`. |
| Touch controls: Show (Automatic / Always / Never) | Works | Front touchscreen is detected as touch; gamepad hides the pad in Automatic. |
| Touch controls: Opacity | Works | Shared touch pad rendering. |
| Touch controls: Edit position and size... | Works | Opens the shared touch layout editor via touch/controller. |
| Touch layout editor: Size slider | Works | Adjusts the selected touch button radius. |
| Touch layout editor: Function combo | Works | Rebinds a selected non-menu touch button to a GBA input; the menu button shows its fixed message. |
| Touch layout editor: Opacity slider | Works | Adjusts touch pad opacity (5-100%). |
| Touch layout editor: Done | Works | Closes the editor and applies the layout. |
| Touch layout editor: Reset | Works | Restores the default touch layout from inside the editor. |
| Touch controls: Reset layout | Works | Restores the default touch layout. |
| Second screen and rumble: Gamepad rumble | N/A | No rumble motor on Vita; rumble calls are a no-op and the control is disabled. |
| Second screen and rumble: Device vibration | N/A | Android-only device vibrator; not shown/available on Vita. |
| Second screen and rumble: Strength | N/A | Rumble strength is a no-op on Vita; control is disabled. |
| Second screen and rumble: Off / Battle map / Unit and battle forecast / Army list | N/A | Vita has a single display; radios are disabled and no second window is opened. |
| Second screen tabs and buttons | N/A | No second screen exists on Vita. |
| Quit game | Works | Exits the app back to VitaShell/livearea. |
| Escape opens the options menu | N/A | No keyboard; use L+R+SELECT, Select+Start or the touch menu button. |
| F1 opens the options menu | N/A | No keyboard; use L+R+SELECT, Select+Start or the touch menu button. |
| Android Back opens the options menu | N/A | Android-only back button; not present on Vita. |
| Guide button opens the options menu | N/A | The Vita controller has no Guide button; use L+R+SELECT. |
| Select+Start opens the options menu | Works | Shared Select+Start combo (excluding A+B soft reset) remains active on Vita. |
| L+R+SELECT opens the options menu | Works | Documented Vita controller combo. |
| Touch menu button (top of touch pad) | Works | Opens the same menu from the front touchscreen. |
| Menu close (Start or Escape) | Works | Start closes on Vita; Escape is N/A (no keyboard). |
| Keyboard menu navigation and activation (arrows/Tab, Enter/Space, Esc) | N/A | No physical keyboard; the shared ImGui keyboard navigation code is unchanged. |
| Controller menu navigation and activation (D-pad / left stick, Cross, Start) | Works | ImGui gamepad navigation, including focus moving into the selected page on Vita. |
| Touch/mouse menu interaction | Works | Front touchscreen taps map to ImGui pointer input; layout editor dragging works. |
| Fullscreen toggle (F11) | N/A | Always fullscreen; no keyboard. |
| Save state hotkey (F5) | N/A | No keyboard; use L+R+Up or Quick saves. |
| Load state hotkey (F8) | N/A | No keyboard; use L+R+Down or Quick saves. |
| Save state controller combo (L+R+Up) | Works | Edge-triggered; saves the last slot used in Quick saves. Combo buttons are not passed to the game. Covered by `tools/port/scenarios/savestate-combo.json`. |
| Load state controller combo (L+R+Down) | Works | Edge-triggered; loads the last slot used in Quick saves. Combo buttons are not passed to the game. Covered by `tools/port/scenarios/savestate-combo.json`. |
| Fast-forward keyboard binding (default Tab) | N/A | No keyboard; use the remappable gamepad binding. |
| Fast-forward gamepad button binding | Works | Remappable; default R3 is absent on Vita hardware, so bind an available button or stick direction in Controls. |
| Fast-forward gamepad axis binding (right-stick direction) | Works | Hold uses the thresholded axis level; Toggle flips once per threshold crossing. |
| GBA keyboard bindings | N/A | No keyboard; use the Vita controller or touch pad. |
| `window_scale` settings.ini option | N/A | Fixed 960x544 fullscreen output on Vita. |
| `fullscreen` settings.ini option | N/A | Always fullscreen on Vita. |
| `vsync`, `integer_scaling`, `smooth_scaling`, `filter`, `sync_to_display`, `frame_blend`, `widescreen`, `widescreen_unit_panel`, `engage_indicators`, `map_battle_stats` settings.ini options | Works | Same shared settings.ini keys as desktop. |
| `[game] skip_intro` settings.ini option | Works | Same as Skip Startup Splashes. |
| `[audio] volume`, `[input] touch_controls`, `touch_opacity`, `stick_deadzone`, `fast_forward_speed`, `fast_forward_toggle` settings.ini options | Works | Same shared settings.ini keys as desktop. |
| `[keyboard]`, `[gamepad]`, `[touch]` bindings/layout in settings.ini | Works | Read, applied and saved; keyboard bindings are usable only with an external keyboard. |
| `[rumble]` settings.ini options | N/A | Accepted and persisted for compatibility, but no-op on Vita. |
| `second_screen` settings.ini option | N/A | Accepted for compatibility, but no-op on Vita. |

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

## Parity scenarios

The shared harness scenarios `tools/port/scenarios/vita-display-parity.json`
(widescreen + unit panel + threat indicators + map battle stats, captured
with `dump_screen`) and `tools/port/scenarios/sdl-menu-parity.json` (opens
the ImGui menu with L+R+SELECT, navigates to the Touch controls Show toggle
with the D-pad, asserts the menu captures exist and verifies the controlled
`settings.ini` value changes from `auto` to `on`) can be run on the desktop
SDL test build and on Vita3K:

```sh
cmake -S . -B build-vita-test-eu -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="${VITASDK:-C:/progs/vitasdk}/share/vita.toolchain.cmake" \
  -DFE8_HOST=vita -DFE8_REGION=eu -DFE8_VITA_TEST=ON
cmake --build build-vita-test-eu
python tools/port/test_harness.py --target vita3k --install-vpk \
  --vpk build-vita-test-eu/fe8.vpk \
  --scenario tools/port/scenarios/vita-display-parity.json \
  --scenario tools/port/scenarios/sdl-menu-parity.json \
  --out build-vita-test-eu/parity-runs --jobs 1
```

The desktop build uses the same scenario files with `--target sdl` (or
`--target headless` for the compile/build checks); `dump_screen` output is
written next to `trace.jsonl` in each run directory. The `sdl-` prefix marks
`sdl-menu-parity.json` (like `savestate-combo.json`) as SDL frontend-only
(`--target sdl` and `--target vita3k`): it opens and asserts the shared ImGui
options menu and the resulting `settings.ini`, which the headless host does
not implement. Every `vita-*.json` scenario passes on all three targets.

The V5-10 scenarios cover the suspend/resume path and both battle renderers:

- `vita-suspend-prologue.json` starts the Prologue (chapter 2), waits for
  `map_ready`, moves the cursor right, captures the map and performs the
  game's suspend save. Its SHA-256-pinned 240x160 capture verifies the moved
  cursor before the game writes the suspend save.
- `vita-resume-prologue.json` chains that save with `start.resume_suspend`,
  captures the resumed map (the trace's `map_ready` cursor is the moved tile
  `3,2`), moves the cursor back onto Eirika (`2,2`) and presses A to select
  her, capturing the selection screen. Its unit assertion verifies Eirika's
  restored state, and distinct SHA-256-pinned 240x160 captures verify the
  restored-cursor map, the cursor moved onto Eirika, and her selection/movement
  range display, so removing either the L or A press fails the scenario.
- `vita-animated-battle.json` enables battle animations and uses
  `edit_units` so the Prologue fight starts immediately, capturing the
  animated battle mid-animation and the map after the battle. This exercises
  the m4a sound-effect player table translation (`m4aMPlayImmInit`).
- `vita-map-animation-battle.json` uses `edit_units` with animations off so
  the map-animation fight starts immediately, capturing the mid-battle map
  animation with the combatants' names and HP bars, and the map after the
  battle.

Select the suspend producer/consumer pair together so the runner passes the
producer's `run.sav` to the resume scenario, and use `--jobs 1` on Vita3K:

```sh
python tools/port/test_harness.py --target vita3k --install-vpk \
  --vpk build-vita-test-eu/fe8.vpk \
  --scenario tools/port/scenarios/vita-suspend-prologue.json \
  --scenario tools/port/scenarios/vita-resume-prologue.json \
  --scenario tools/port/scenarios/vita-animated-battle.json \
  --scenario tools/port/scenarios/vita-map-animation-battle.json \
  --out build-vita-test-eu/v510-runs --jobs 1
```

Run the same scenario files on the headless build with `--target headless
--exe build-headless-eu/fe8_headless.exe --rom <ROM>` and the same
`--scenario` arguments. All `vita-*.json` scenarios (these four plus
`vita-display-parity.json`) pass on both `--target vita3k` and `--target
headless`.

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
