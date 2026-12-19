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

> **Status (sdl2w port, phase 3):** the Vita build is excluded until the Vita
> phase of `docs/DESIGN-SDL2W-PORT.md`. The SDL3 host (`port/src/host_sdl.c`)
> and its SDL3/ImGui build were removed, so configuring `FE8_HOST=vita` stops
> with a CMake error pointing at that design doc. The text below describes the
> previous SDL3-based Vita port and is kept as the reference for the Vita
> phase; nothing here builds or is verified today. The second screen and
> Android rows of the checklist refer to features that were dropped.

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
| Video: Widescreen unit panel | Works | Portrait, level, HP, stats and weapon of the selected/hovered unit, pixel-identical to the desktop frame on the physical Vita (`vita-display-panel`: friendly, selected, hovered enemy; `vita-display-parity`: selected unit). Enabling it in the options menu applies at once and persists `widescreen_unit_panel = true` (`sdl-display-menu`, hardware run). See "Display parity evidence". |
| Video: Threat indicators | Works | Threat highlight and attack arrows on a hovered movement destination (`vita-display-threat`) and the `!` badge with red tinge on an enemy holding an effective weapon (`vita-display-danger`) match the desktop frame on hardware; the pre-battle forecast, including its weapon icons, matches too (`vita-display-parity`). |
| Video: Map battle stats | Works | HIT/MT/CRT boxes and the panel BATTLE card of a map-animation battle match the desktop frame on hardware (`vita-display-parity`, capture `display-battle`). |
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
- `fe8_eu.sav` or `fe8_us.sav` (region-specific cartridge save). Save writes
  never block a frame: the game's SRAM flush copies the data and a background
  thread (`fe8_save`) writes `<file>.tmp`, moves the committed save to
  `<file>.bak`, renames the new file into place and only then removes the
  backup, so a complete copy exists at every instant and a reader never sees a
  torn file. A newer write replaces one that has not started, so the newest
  save is always the one on disk, in order, and coalescing over a request that
  never committed does not advance what a flush may report as covered, and a
  request for another file never discards a waiting one (one waiting job per
  file; fresh requests are written before retries of a failing file). One I/O mutex
  serializes the worker and the synchronous fallback (used when no thread or
  memory is available), so they can never reorder. Each request has a
  generation number and a flush reports success (`true`) only after a write
  covering its newest generation is committed to the card; a write that fails
  is kept (not dropped) and retried by the next flush or request, and a flush
  that still cannot commit after 3 retry attempts really made (or times out
  waiting for the worker) logs it and returns `false`. A failed inline write
  keeps its data (a static reserve when malloc fails). The core lives in `port/src/save_writer.c`;
  `python tools/port/save_writer_test.py` builds an offline check of
  coalescing during an in-flight write, failed writes and the synchronous
  fallback, a failing file next to a healthy one, a stalled worker and an
  allocation failure. The completion counter exists only in the test build.
  Each write syncs the file data before the rename and the device after it,
  and the backup is removed only afterwards. The card is written only when the game itself writes SRAM
  (automatic suspend saves, manual Suspend, chapter saves) and on an orderly
  quit (`SDL_EVENT_QUIT`, end of `Port_Main`), which flushes and waits for the
  writer. There is deliberately no power callback or background/terminating
  save hook: pressing the PS button only pauses the app, the OS freezes every
  thread including the writer, and an in-flight write simply finishes after
  wake.
  At the next start `fe8_*.sav` missing is recovered from a full-size
  `.sav.tmp` (the finished newest write), else from `.sav.bak`, and the
  recovered file is renamed back into place. A primary of the wrong size is
  treated the same way.
- `settings.ini` (shared SDL frontend settings; created with defaults on first
  run, with `skip_intro = true` so boot goes straight to the save menu)
- `fe8_eu.log` or `fe8_us.log` (region-specific boot log; bounded to 128 KiB
  with a single `.old` rotation backup). Lines are queued and written by a
  background thread; the thread and every `Port_VitaLogFlush` caller take one
  drain mutex, so a single owner at a time holds the batch buffer and the file.
  Every write result is checked, partial writes are completed, and data that
  could not be written (open or write failure) is kept and retried first on the
  next drain; a flush returns `false` while anything is still unwritten. The
  retry buffer never evicts bytes it accepted: overflow is dropped, counted and
  written as a `log: N write failures, M bytes lost` notice (a flush reports
  failure once for it), and a failed flush at quit is reported on the debug
  console.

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

## Display parity evidence

`vita-display-*.json` and `sdl-display-menu.json` capture each feature added on
desktop at the moment it is visible, and `--target vita3k` / `--target vita-hw`
fail the run unless the Vita draws it like the desktop does:

| Scenario (capture) | Feature shown |
| --- | --- |
| `vita-display-panel` (`panel-friendly`, `panel-selected`, `panel-enemy`) | Unit panel on a friendly unit under the cursor, on a selected unit and on a hovered enemy |
| `vita-display-threat` (`threat-destination`, `threat-destination-2`) | Threat highlight and attack arrows on a hovered movement destination with enemies in range |
| `vita-display-danger` (`danger-badge`) | `!` badge and red tinge on an enemy with a weapon effective against the selected mounted unit |
| `vita-display-parity` (`display-selection`, `display-forecast`, `display-battle`) | Panel on a selected unit, the pre-battle forecast, and a map-animation battle with HIT/MT/CRT boxes plus the panel BATTLE card |
| `sdl-display-menu` (`menu-video`, `menu-panel`) | Panel enabled from the options menu (Video page), persisted in `settings.ini`, and shown after the menu closes |

How the comparison works (`compare_with_reference` in `tools/port/test_harness.py`):

- Every `dump_screen` step also writes `NAME.frame.ppm`, the 284x160 game
  frame the renderer produced (panel, arrows, badges and boxes are drawn into
  it). The runner runs the same scenario on the desktop SDL build
  (`build-sdl-harness/fe8.exe`, `--reference-exe`) and compares each
  `NAME.frame.ppm` with the desktop one. The Vita `NAME.ppm` (the 960x544
  display read-back) is kept as visual evidence only: Vita3K's display queue
  can hand back an older frame, so it is not what is compared.
- A pixel differs when a channel differs by more than 40. The 44-column unit
  panel and the map area must each differ in at most 0.5% of their pixels.
- Small features cover far less than 0.5% of the frame (the danger badge is 35
  pixels), so for every display feature a scenario turns on the runner also
  runs the desktop with only that feature off. The pixels that differ between
  the two desktop runs are the feature itself, and the Vita capture must match
  the desktop on at least 90% of them. Feature pixels are compared with a
  per-channel tolerance of 8, not 40, so the faint red enemy tint (about 150
  pixels around the 35-pixel badge) counts as part of the feature. A capture that should show a feature
  but whose desktop reference does not (`COMPARE_REQUIRED`) fails as a broken
  scenario.
- `--disable-feature unit_panel|threat_indicators|map_battle_stats` turns a
  feature off in the Vita run only. Each such run fails: without the panel
  `panel-*`/`display-*` differ in 88-93% of the panel columns, without threat
  indicators `threat-destination` misses 154/154 arrow pixels and `danger-badge`
  35/35, without map battle stats `display-battle` misses 4051/4051 box pixels.
- Captures that must show the unit panel also fail unless the panel columns of
  both the desktop and the Vita capture hold unit details (the cream portrait,
  level, HP and stat text), so a blank dock cannot pass even when both hosts
  show the same layout.
- `--strip-tint` removes only the enemy tint from the Vita capture before the
  comparison (the badge stays). `vita-display-danger --strip-tint` fails on
  Vita3K and on the physical Vita with `threat_indicators drawn in 155 pixels
  of the desktop capture, 120 differ`.
- `--no-reference` skips the comparison; `--compare A.ppm B.ppm` runs it on two
  files.
- Steps whose id ends in `.desktop` / `.vita` run only on that kind of host (the
  options menu lists Fullscreen on desktop only).

Measured on the physical Vita (192.168.0.148, run directories
`build-vita-test-eu/v21hw4/*`): every capture of all five scenarios has 0
differing pixels of 45,440 against the desktop frame and every feature mask
(35 danger-badge, 154/177 threat, 4051 battle-box pixels) matches 100%.
`vita-display-danger --disable-feature threat_indicators` on the Vita fails
with `threat_indicators drawn in 35 pixels of the desktop capture, 35 differ`.

Normal-play evidence: a release VPK (`FE8_VITA_TEST=OFF`) has no input
injection or capture, so it cannot be driven or screenshotted. The release
build never takes the scenario frame-skip path, and `--vita-realtime` makes
the test VPK render every frame like normal play too; the four vita-display
scenarios and `sdl-display-menu` (panel enabled in the options menu,
`widescreen_unit_panel = true` written to `settings.ini`, panel shown after the
menu closes) pass the same comparison on the physical Vita in that mode
(`build-vita-test-eu/hw-runs/*-3q1hzmmk`, `-jqo5kmbr`, `-8fallan1`,
`-trb1b3q3`, `-k_se8qak`). The release VPK itself was only built, not driven.

The paced hardware perf scenarios still average 16.74 ms with no frame over
20 ms and no audio underruns.

Causes found while doing this, all fixed:

- Hardware scenario runs skip the pixel render on non-capture frames. The
  widescreen layout state that carries from frame to frame (the dock debounce
  and the last unit the panel shows while a selected unit has left the map's
  unit grid) therefore never advanced, and the panel came out as an empty blue
  box. `Port_WideSkipFrame` now advances that state on skipped frames. Normal
  play renders every frame and was not affected; the staged `settings.ini`
  value was never the cause (the harness applies `display.unit_panel` itself).
- Forecast weapon icons were missing on the Vita: `src/icon.c` masked the icon
  tile offset with the address of VRAM, which is only 128 KiB aligned at the
  fixed GBA address. The offset alone is masked now (identical on desktop).

## Parity scenarios

The shared harness scenarios `tools/port/scenarios/vita-display-parity.json`
(widescreen + unit panel + threat indicators + map battle stats, captured
with `dump_screen`; the other `vita-display-*` scenarios are listed above) and `tools/port/scenarios/sdl-menu-parity.json` (opens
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

## Physical Vita hardware target (`--target vita-hw`)

`tools/vita/deploy.py` drives a PS Vita running VitaCompanion (v1.12):
configurable via `--ip` or `FE8_VITA_IP` (default `192.168.0.148`). STEP 0
probes both port `1337` (FTP) and port `1338` (commands) with a 3-second
connect timeout; if either fails it stops with
`BLOCKED: Vita unreachable at <ip>, please wake it and leave it on the home screen`.
Otherwise it sends `nosleep on`.

```sh
python tools/vita/deploy.py --ip 192.168.0.148 --check
python tools/vita/deploy.py --ip 192.168.0.148 --vpk build-vita-test-eu/fe8.vpk
python tools/vita/deploy.py --install-only --vpk build-vita-test-eu/fe8.vpk
```

On first deployment `deploy.py` extracts the VPK locally, uploads it over FTP
to `ux0:temp/FE8GMEU01`, and sends `promote ux0:temp/FE8GMEU01` (the app
Title ID must be `FE8GMEU01`; other apps, `ur0:tai/config.txt` and plugins are
never modified). Later deployments send `quit FE8GMEU01`, upload the new
`eboot.bin` to `ux0:app/FE8GMEU01/eboot.bin`, and send `launch FE8GMEU01`.
The ROM is verified against `fe8_eu.sha1` and uploaded to
`ux0:data/super-sacred-stones/fe8_eu.gba` only when it is missing. A normal
deployment leaves the launched app running; `--install-only` quits the app
and leaves the Vita on the home screen. The shared scenario runner always
quits `FE8GMEU01` when a run finishes (or times out), including on crashes.

The shared scenario runner adds `--target vita-hw`:

```sh
python tools/port/test_harness.py --target vita-hw --ip 192.168.0.148 \
  --rom "C:/path/to/Fire Emblem - The Sacred Stones (Europe).gba" \
  --vpk build-vita-test-eu/fe8.vpk \
  --scenario tools/port/scenarios/vita-suspend-prologue.json \
  --scenario tools/port/scenarios/vita-resume-prologue.json \
  --out build-vita-test-eu/hw-runs
```

For each run it clears `ux0:data/super-sacred-stones/test/run/`, uploads
`scenario.json`, `fixtures/` and any staged `settings.ini` over FTP, deploys
and launches the app, polls `run/` until `trace.jsonl` contains a `run_end`
record or the scenario's `wall_seconds` expires, pulls `run/`, the frame
capture dumps and `fe8_eu.log`, evaluates the same assertions as the desktop
targets, and quits the app. On a crash it fetches newly created
`ux0:data/*.psp2dmp` files (gzip-compressed ELF cores) and decodes them with
`vita-parse-core` when present, otherwise extracts the saved PC and maps it
with `arm-vita-eabi-addr2line`. The ELF used is never a fixed path: it is the
`fe8_vita` next to the deployed `--vpk`, accepted only when the SHA-256 of that
ELF, of the build's `fe8_vita.self` and of the VPK's `eboot.bin` all match the
`fe8_vita.stamp` the build writes after packing the VPK
(`packaging/vita/stamp.cmake`); otherwise symbolization is disabled, the raw
crash PC is reported, and the log says why.

Safety and timing rules of the runner:

- The fast `eboot.bin` redeploy first reads the VPK's `sce_sys/param.sfo` and
  refuses to touch the installed app unless `TITLE_ID` is `FE8GMEU01`.
- Polling takes an absolute deadline: connect, login, every command, the
  passive data connection (its connect timeout is refreshed right before it is
  opened) and every chunk of a transfer use the time that is left, all on the
  calling thread (no watchdog thread touches ftplib objects). The session is
  dropped without QUIT after a timeout, and a `run_end` retrieved after the
  deadline is never accepted. Artifact retrieval and the final quit afterwards
  have their own normal timeouts.
- **A fast redeploy does not change the app's memory budget.** The budget a
  `vita-make-fself` flag such as `-m` asks for is applied when the app is
  promoted, so after changing SELF flags (or whenever the startup log looks
  wrong) run `tools/vita/deploy.py --force-install`.

By default hardware scenarios run unpaced and skip the software PPU pixel
render on non-capture frames (scanline IRQs and DMA still run), which keeps the
whole V5-10 suite well inside its `wall_seconds`. `--vita-realtime` paces the
`vita-perf-*` scenarios in real time (it stages `test/realtime.txt`): every
frame is rendered and presented through the GXM renderer at 59.73 Hz. The
`FE8_VITA_TEST` build logs `perf window:` lines (`start`/`end` frame, average
and worst frame time, slow frames, audio queue dry/drop counts) to
`fe8_eu.log`; a window holds the frame samples `start <= index < end` (one per
presented game frame, indexed by the frame count) and closes after 15 frames
and also exactly on every `map_ready`, `battle_start`, `battle_end` and
`run_end` trace event, so none straddles a boundary. The windows are kept in
memory and written in one block at `run_end`, with a `perf stages:` line every
8 windows and a `perf slow frame:` line per frame over 20 ms (see below). The
runner takes only the lines appended by the current run: the pulled log must
extend the pre-run baseline (or, after one rotation, the rotated `.old` must
extend a non-empty baseline and differ from the pre-run `.old`); an empty or
absent baseline proves nothing (presence is tracked apart from content, so a
newly appearing empty `.old` is also a change), so a rotated log without a
pre-run file to match fails the scenario instead of guessing. Baselines are
taken for every `fe8_*.log` and `.log.old` present before the run, and a
listed baseline that cannot be read aborts the run. Each segment must be covered
by windows that are contiguous and unique with `frames == end - start` exactly
(no gap, no duplicate, no missing sample), and the scenario fails unless every
paced segment averages 16.0-17.5 ms per frame, has at most 1% of frames over
20 ms and no audio underruns after the first second. Underruns are counted by
the frame they happened in (`perf dry frame: index=N count=K` lines); only the
first 60 frames of the run are exempt, whatever window they fall in. Segments
are attributed to trace events and together cover everything from `map_ready`
to `run_end`: map play is every interval before, between and after the battles
(each one checked for coverage, held to the same average/slow/underrun
thresholds on its own, and merged into the `map` figures; each window's
underrun total must equal its `perf dry frame:` records); each battle
runs from a `battle_start` (which carries the number of combat rounds the
engine generated) to its `battle_end`. It prints
`PERF <scenario> map|battle N: frames=... seconds=... avg_frame_ms=...
worst_frame_ms=... slow_frames=... audio_dry=... audio_dropped=...` and writes
`perf.json`. `vita-perf-save` suspends the game (a real SRAM write) 12 times while paced
and stages `test/realsaves.txt`, so the harness does not hold the writes back:
they go through the same background writer as normal play, the run fails if any
frame is over 20 ms or underruns, at least 5 write completions (successful
commits to the card, not requests) must land between the `map_ready` event and
`run_end` (the count is snapshotted when `run_end` is traced, before the
shutdown flush, so a write that only finishes because teardown waits cannot
count) before
`run_end`, and at `run_end` the newest write must be what is on the card. `vita-perf-map` must cover 60 s of paced map frames; the
`vita-perf-battle-*` scenarios fail unless a battle with combat rounds was
timed. Run them with their producer:

```sh
python tools/port/test_harness.py --target vita-hw --vita-realtime --rom ... \
  --vpk build-vita-test-eu/fe8.vpk --scenario tools/port/scenarios/vita-suspend-prologue.json \
  --scenario tools/port/scenarios/vita-perf-map.json \
  --scenario tools/port/scenarios/vita-perf-battle-anim.json \
  --scenario tools/port/scenarios/vita-perf-battle-map.json --out build-vita-test-eu/hw-perf
```

FTP robustness: every read in `tools/vita/deploy.py` (greeting and multi-line
replies, `NLST` listings, transfers) is bounded by the run's absolute deadline,
not per recv. `python tools/vita/test_ftp_deadline.py` shows it against a local
server that drips replies (each fragment well inside the old per-recv timeout). The deadline is also checked when an already-buffered line is consumed and before a reply or listing is returned, and complete over-long lines are rejected too (the same script covers prebuffered replies, an expired deadline and an oversized line). `python tools/vita/test_run_evidence.py` checks strict log matching and the per-interval perf report offline.

The log writer's single drain owner is checked on hardware with
`python tools/vita/check_log_stress.py --vpk build-vita-test-eu/fe8.vpk`: it
stages `test/logstress.txt`, the test build then logs 4 threads x 300 numbered
lines with concurrent flushes at startup, and the script verifies the pulled log
holds every line once, in order and unbroken.

### Real-time pacing on hardware: what cost 30-45 ms per frame

V5-16's paced runs averaged 25-33 fps with thousands of audio underruns, while
the same scenes ran unpaced at 4-8 ms. The `FE8_VITA_TEST` build now times each
stage of every frame (`perf stages:`; `game` = engine update, `render` = vblank
+ software PPU, `apu`, `present` = texture upload/draw/flip, `input`, `wait`),
and the numbers named the causes (battle scene, per frame, before -> after):

| cause | before | after |
|---|---|---|
| ARM clock never raised (Vita apps start at 333 MHz) | PPU 34 ms | 444 MHz (`scePowerSetArmClockFrequency` etc. at startup) |
| software PPU on one core (no OpenMP in the Vita toolchain) | 34 ms | scanlines on 3 threads, ~11 ms |
| generic per-pixel BG loop and composite | BG 16 ms, composite 11 ms (CPU) | whole-tile BG spans; composite stops at the first opaque layer |
| one log line (open/append/close on the memory card + console print) | ~45 ms stall each | queued to a background thread |
| perf windows logged every 15 frames, trace records flushed per event, isolated-SRAM write + verify | 50-90 ms hitches | kept in memory and written at `run_end` |
| `SDL_DelayPrecise` oversleeping 3+ ms and waiting *after* the flip | 20 ms frames, jittery flips | kernel sleep to 4 ms before the tick, then spin; the wait runs just before the flip |
| audio queue empty at every push (device drains whole buffers) | thousands of underruns | 3 frames of silence primed at start |

Desktop, Android and headless pacing, audio and PPU output are unchanged (the
BG/composite changes were checked byte-for-byte against the previous renderer on
the headless scenario dumps, and the threaded Vita render against a serial one
every 16th render in unpaced test runs: `mismatches=0`). None of the
timing/logging deferral exists in the release build.

### Rendering on hardware: GXM, and what had broken it

The hardware build uses SDL3's GXM renderer on the real display (the startup
log prints `renderer: VITA gxm` and the free-memory lines). Earlier hardware
runs failed with `SCE_GXM_ERROR_OUT_OF_MEMORY` and logged
`free memory: user=16777216 cdram=0 phycont=0`. The cause was not the GBA
memory backend or the newlib heap but the SELF memory flags in
`CMakeLists.txt`: `vita_create_self(... MEMSIZE 65536)` passes `-m 65536` to
`vita-make-fself`, which makes the app a "system mode" app with a fixed 64 MiB
budget and no CDRAM or physically contiguous memory. The ~54 MiB of static GBA
regions then left ~10 MiB of user memory and none for the GPU. Measured on the
Vita at app start (same code; only the SELF flags differ, each freshly
promoted):

| SELF flags | user free | cdram | phycont | renderer |
| --- | --- | --- | --- | --- |
| `-m 65536` (old) | 10 485 760 | 0 | 0 | `SDL_Init` fails (no heap) |
| `-pm 16384` | 75 497 472 | 117 440 512 | 27 262 976 | GXM, ok |
| none (now) | 75 497 472 | 117 440 512 | 27 262 976 | GXM, ok (94 371 840 cdram left after the renderer) |

No newlib heap override, ROM-loading change or PPU/screen2 buffer reduction is
needed. A second trap found on the way: `-s` (a safe eboot, i.e. dropping
`UNSAFE`) blocks access to `ux0:data/super-sacred-stones`, so the ROM looks
missing; keep `UNSAFE`. Release builds (`FE8_VITA_TEST=OFF`) compile out all
harness, perf and dump hooks.

Measured on the physical Vita with the GPU renderer (paced, 59.73 Hz target):
map play (3855 frames, 153 s) averages 39.7 ms/frame with a 136 ms worst
frame, the animated battle 41.9 ms (worst 128 ms) and the map-animation battle
39.5 ms (worst 94 ms); every frame is slow (about 25 fps) and the audio queue
runs dry on every frame. Sub-60 fps is a finding, not yet optimized.
