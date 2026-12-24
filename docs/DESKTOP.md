# Desktop development guide

This repo is the **desktop-first working codebase** for a modified *Fire Emblem:
The Sacred Stones*: the [fireemblem8u](https://github.com/FireEmblemUniverse/fireemblem8u)
decompilation compiled as native C, plus a platform layer built on
[sdl2w](https://github.com/benjamin-t-brown/sdl2w) and SDL2 (design:
`docs/DESIGN-SDL2W-PORT.md`). Edit the game's C, rebuild, run. No emulator is
involved.

The desktop frontend is **Windows x86-64 only** for now. Linux, the PS Vita and
the web are ported in later phases of the sdl2w port; the old SDL3 frontend,
the Android app and the second screen were removed. The headless host
(`FE8_HOST=headless`) is the only other build.

## 1. What you need

- Windows 11 x86-64 with MSYS2 UCRT64: clang, lld, CMake >= 3.22, Ninja,
  Python 3, Git, and the SDL2 packages.
- Your own **Fire Emblem: The Sacred Stones** ROM:
  - USA: SHA-1 `c25b145e37456171ada4b0d440bf88a19f4d509f`
  - EU: SHA-1 `51b166dcca231369d7f98000766746dd4b98839c`
  The repo ships no game data; the ROM is read at startup.

## 2. Build and run (Windows, MSYS2 UCRT64)

Open the **MSYS2 UCRT64** shell (`ucrt64.exe`) and install the toolchain and
SDL2 libraries:

```sh
pacman -S --needed git mingw-w64-ucrt-x86_64-{clang,lld,cmake,ninja,python}
pacman -S --needed mingw-w64-ucrt-x86_64-{SDL2,SDL2_image,SDL2_mixer,SDL2_ttf,SDL2_gfx}
```

From the repo root, set `rom` to the path to your own ROM (quote it if it has
spaces). The first configure also fetches Dear ImGui and needs network access
to GitHub.

```sh
rom='/c/path/to/fe8_eu.gba'  # replace with your ROM path
export PATH=/c/progs/msys2/ucrt64/bin:$PATH

# Headless (no window, for tests and CI)
cmake -S . -B build-headless-eu -G Ninja -DFE8_HOST=headless -DFE8_REGION=eu   -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang   -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_ASM_COMPILER=clang
ninja -C build-headless-eu
./build-headless-eu/fe8_headless.exe --rom "$rom" --frames 600   --dump-every 0 --save build-headless-eu/fe8_headless.sav

# Windowed app (sdl2w, the default host)
cmake --preset windows            # Release, EU, build-windows/
cmake --build build-windows
./build-windows/fe8.exe "$rom" [--frames N]   # --frames: quit after N frames
```

For a USA ROM use `-DFE8_REGION=us` and separate build directories. To launch
the windowed app without a ROM argument, place `fe8_eu.gba` next to `fe8.exe`
(`fe8_us.gba` for a USA build) or select your ROM in the file picker.

- Settings, saves and save-state slots live in the per-user data folder
  (`settings.ini`, `fe8_eu.sav`, ...).
- Controls: X=A, Z=B, A=L, S=R, Enter=Start, Backspace=Select, arrows=D-pad,
  Esc/F1 or Select+Start = options menu (video, widescreen, touch pad layout,
  quick saves F5/F8, fast-forward). Every key and button is remappable.
- `windows-harness` is the same preset with `FE8_TEST_HARNESS=ON`
  (`build-windows-harness/`); `tools/port/test_harness.py --target sdl` uses its
  `fe8.exe` by default. The frontend draws every GBA picture with the GPU
  renderer, including mosaic, OBJ windows and forced blank. Use `--oracle`
  to compare it with the software PPU. Raw PPM assertions use reference
  pixels, while screen captures use the SDL presentation.
- sdl2w is the bmin version (branch `fe8-bmin`) and comes with bmin through
  their classic headers and static libraries (`libsdl2w.a`, `libbmin.a`, built
  by CMake from the sources, headers staged under `<build>/sdl2w-bundle/include`;
  never the named modules). The presets use the development checkouts
  `FE8_SDL2W_DIR=C:/progs/sdl2w` (branch `fe8-bmin`) and
  `FE8_BMIN_DIR=C:/progs/bmin-e60f65b` (a bmin checkout at `e60f65b`). With
  either empty (`-DFE8_SDL2W_DIR= -DFE8_BMIN_DIR=`) CMake fetches that
  dependency at the commit pinned in CMakeLists.txt (override with
  `FE8_SDL2W_REV` / `FE8_BMIN_REV`). The sdl2w pin is `main` at `9e37cc5`
  (PR #3); the bmin pin is `e60f65b`.
- Dear ImGui (the options menu, `port/src/menu.cpp`) is fetched at a pinned tag
  with its SDL2 and SDL_Renderer backends.
- The SDL2 DLLs are delay-loaded and copied next to `fe8.exe`; the image is at
  `0x10000000` with ASLR and relocations off.
- `FE8_HOST=vita` is rejected by CMake until the Vita phase of the port.

### End-to-end campaign sweep

An occasional crash sweep of every chapter of Sacred Stones and Cerulean
Crescent (`docs/DESIGN-E2E-CAMPAIGN.md`). Build the harness first
(`windows-harness` in the Sacred Stones worktree, `cc-windows-harness` in the
Cerulean Crescent one), then:

```sh
python tools/port/e2e_campaign.py --game cc --target sdl --fast-forward 8 --probe-ui
python tools/port/e2e_campaign.py                      # both games, sdl, FF 8, UI probe
python tools/port/e2e_campaign.py --game ss --route eirika --target headless
python tools/port/e2e_campaign.py --self-test          # crash report parsers only
```

Every run is under `gdb`, on the hidden test desktop, with audio off and its own
save and settings in the output directory (`--out`, default
`build-e2e-campaign/<time>/`); `%APPDATA%` saves are not touched.

| Option | Meaning |
| --- | --- |
| `--game ss\|cc\|both` | default `both` |
| `--route all\|eirika\|ephraim\|main` | `main` is Cerulean Crescent's one route |
| `--target sdl\|headless\|vita-hw` | default `sdl`; see `packaging/vita/README.md` for the Vita |
| `--fast-forward N` | game frames per drawn frame, default 8, at least 5 unless `--oracle` |
| `--no-probe-ui` | skip the Stat Screen and HelpBox probe |
| `--no-stop-on-fail` | keep going after a failing route |
| `--ss-repo`, `--cc-repo`, `--ss-rom`, `--cc-rom` | default to `C:/progs/super-sacred-stones[-cc]` and the ROMs under `C:/progs/msys2/tmp/opencode/rom/` |

Both worktrees need the `fast_forward` / `probe_ui` sweep support; the runner
reports `BLOCKED` (exit 2) if one lacks it or a build or ROM is missing. A
failure exits 1 and stops at the first crash, event error, unhandled CC ASMC,
hang, wrong chapter or GPU fallback. `e2e-report.md` and `e2e-report.json` give
the chapter, frame, turn, phase and category, the `gdb` backtrace, registers
and fault address, the Proc tree and event engine state, and the last 10 trace
records. A passing run lists each chapter's frames, probed items, GPU share,
speed against 59.73 Hz and wall time.

## 3. Desktop parity checklist (sdl2w host vs the removed SDL3 host)

Status on the sdl2w host (`port/src/host_sdl2w.cpp`, `port/src/menu.cpp`)
against what the removed SDL3 host offered: **Works**, or **Dropped by design**
(second screen, device vibration, Android; decided in
`docs/DESIGN-SDL2W-PORT.md`; their code is gone). The menu opens with Esc, F1, a
controller's Guide button, Select+Start, or L+R+Select; Start or Esc closes it.
Scenario runs (`--target sdl`) drive it with the virtual gamepad keys.

Menu options (page: option):

| Page: option | Status |
| --- | --- |
| Resume / Quit game | Works |
| Quick saves: 4 slots with thumbnail and date, Save, Load | Works |
| Controls: keyboard and gamepad rebinding (Esc cancels, Delete unbinds), Clear, Stick dead zone, Reset controls | Works |
| Video: Fullscreen | Works |
| Video: Skip Startup Splashes | Works |
| Video: Integer scaling, Smooth filter | Works |
| Video: Effect (None / LCD / CRT, render targets) | Works |
| Video: Widescreen (Off / Auto / 16:10 / 16:9 / 2:1) | Works |
| Video: Widescreen unit panel, Threat indicators, Map battle stats | Works |
| Video: GPU rendering | Always on. Frame blending uses the GPU frame history |
| Video: Vertical sync (`SDL_RenderSetVSync`) | Works |
| Video: Match the game speed to the display, Blend frames, pacing status text | Works |
| Sound and speed: Volume, Fast forward Speed, Hold/Toggle | Works |
| Touch controls: Show (Automatic/Always/Never), Opacity, Reset layout | Works |
| Touch controls: Edit position and size (layout editor, mouse drag) | Works |
| Layout editor: Function (which GBA input a button sends) | Works |
| Layout editor: Opacity slider | Works |
| Layout editor: Done (saves the layout) | Works |
| Layout editor: Reset (default layout) | Works |
| Sound and speed: fast-forward binding hint (key and gamepad shown under the Hold/Toggle option) | Works |
| Navigation: keyboard (arrows, Enter, Esc) | Works |
| Navigation: controller (D-pad, A/B, held buttons ignored until released) | Works |
| Navigation: pointer (mouse click, wheel, drag sliders) | Works |
| Rumble: Gamepad rumble, Strength | Works |
| Rumble: Device vibration (Android) | Dropped by design |
| Second screen (Off / Battle map / Unit and forecast / Army list) | Dropped by design |

Hotkeys and controller combos:

| Input | Status |
| --- | --- |
| Esc, F1: open the menu | Works |
| Android Back key: open the menu | Dropped by design (Android) |
| F5 save state, F8 load state (last slot used) | Works |
| F11 fullscreen (saved to settings.ini) | Works |
| Controller Guide, Select+Start, L+R+Select: menu | Works |
| Controller L+R+Up save state, L+R+Down load state | Works |
| Fast-forward key, button, or right-stick axis (hold or toggle) | Works |
| On-screen touch pad and its menu button (finger events) | Works |
| Second window / AYN Thor second screen input | Dropped by design |

`settings.ini` keys:

| Key | Status |
| --- | --- |
| `[video]` `window_scale`, `fullscreen`, `vsync`, `integer_scaling`, `smooth_scaling`, `filter`, `sync_to_display`, `frame_blend`, `widescreen`, `widescreen_unit_panel`, `engage_indicators`, `map_battle_stats` | Works |
| Renderer selection | GPU rendering is built in. Older `gpu_renderer` entries are ignored |
| `[video]` `second_screen` | Dropped by design (ignored on load, left out when settings.ini is rewritten) |
| `[game]` `skip_intro` | Works |
| `[rumble]` `gamepad`, `strength` | Works |
| `[rumble]` `device` | Dropped by design (ignored on load, left out when settings.ini is rewritten) |
| `[audio]` `volume` | Works |
| `[input]` `touch_controls`, `touch_opacity`, `stick_deadzone`, `fast_forward_speed`, `fast_forward_toggle` | Works |
| `[keyboard]` bindings (a, b, select, start, right, left, up, down, r, l, fast_forward) | Works |
| `[gamepad]` bindings (button and/or stick axis; the old SDL3 button names still parse) | Works |
| `[touch]` layout (`up` ... `menu`) | Works |

Also on this host: the window is resizable
and auto widescreen follows its shape. ROM selection:
the ROM argument, the private copy in the settings folder and
`fe8_<region>.gba` next to the exe are tried first; if none is usable (or the
ROM is rejected) a "Choose your own ROM dump" screen opens the Windows Open
dialog (Enter, A, Start or a click browses; Esc or B quits; cancelling the
dialog stays on the screen). The picked file goes through the same hash check
and is cached as the private copy.
