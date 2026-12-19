# Desktop development guide

This repo is the **desktop-first working codebase** for a modified *Fire Emblem:
The Sacred Stones*: the [fireemblem8u](https://github.com/FireEmblemUniverse/fireemblem8u)
decompilation compiled as native C, plus the SDL3 platform layer from
[kalasyan/fire-emblem-ss-recomp](https://github.com/kalasyan/fire-emblem-ss-recomp).
Edit the game's C, rebuild, run. No emulator is involved.

(For the PS Vita plan see `~/fe8-vita/NOTES.md`: the fixed-address memory layout
this port relies on does not exist in Vita user space, so the Vita build will
need a relocated/relocatable variant of this tree. Desktop work stays on this
tree.)

## 1. What you need

- Linux (tested) or macOS with a C/C++ compiler (clang or gcc), CMake ≥ 3.22,
  Ninja, Python 3. On Debian/Ubuntu:
  `sudo apt install clang lld cmake ninja-build python3` (plus the SDL3 Linux
  build deps from <https://wiki.libsdl.org/SDL3/README-linux#build-dependencies>
  for a windowed build: X11 or Wayland headers etc.).
- No SDL3 or Dear ImGui install is needed: CMake fetches SDL3 3.4.18 and ImGui
  1.92.9b from source on the first configure (`_deps/` under the build dir).
- Your own **Fire Emblem: The Sacred Stones** ROM:
  - USA: SHA-1 `c25b145e37456171ada4b0d440bf88a19f4d509f`
  - EU: SHA-1 `51b166dcca231369d7f98000766746dd4b98839c`
  The repo ships no game data; the ROM is read at startup.

## 2. Build and run (windowed desktop app)

**Pick your region**: the build is region-specific. Upstream's default is `us`;
for the European ROM add `-DFE8_REGION=eu` (or `FE8_REGION=eu` with the script).

```sh
cmake -B build-eu -G Ninja -DFE8_HOST=sdl -DFE8_REGION=eu -DCMAKE_BUILD_TYPE=Release
ninja -C build-eu
./build-eu/fe8                  # finds rom.gba in the pref folder, fe8_us.gba/fe8_eu.gba next to the exe, or opens a picker
./build-eu/fe8 path/to/rom.gba  # or pass the ROM explicitly
# or: FE8_REGION=eu ./build-desktop.sh sdl build-eu
```

### Verified on this workspace (2026-12-15)

- `fe8_eu.gba` = `~/fe8-vita/roms/fe8_eu.gba` (33,554,432 bytes, SHA-1
  `51b166dcca231369d7f98000766746dd4b98839c` → matches the EU build).
- Headless EU build (`build-headless-eu`): 3,000 frames with scripted presses
  (`--press 700:A:3 --press 1500:S:3 --press 2100:A:3`) go through
  language select (ENGLISH) → Health & Safety notice → Intelligent Systems logo →
  title screen ("PRESS START"). Frame dumps in `~/fe8-vita/shots/`.
- Desktop SDL EU binary: `build-sdl-eu/fe8` built (the server has no display; the
  game code was validated through the headless host).

- Settings, saves and save-state slots:
  `~/.local/share/fire-emblem-ss-recomp/fe8/` (`settings.ini`, `fe8_us.sav`, …).
- Controls: X=A, Z=B, A=L, S=R, Enter=Start, Backspace=Select, arrows=D-pad,
  Esc/F1 or Select+Start = options menu (video, widescreen, touch pad layout,
  quick saves F5/F8, fast-forward). Every key and button is remappable.
- Headless server / no display (like this machine): configure with
  `-DSDL_UNIX_CONSOLE_BUILD=ON` and/or run with `SDL_VIDEODRIVER=dummy`.
  Windowed desktop builds should leave that option off.

### Build on a machine without system compilers/cmake (this box)

This machine has no gcc/clang/cmake/ninja and no sudo. A user-local toolchain
lives in `~/fe8-vita/.venv` (cmake, ninja, zig cc as `~/fe8-vita/zigcc` /
`zigcxx`). zig cc refuses `-fno-pic`, hence the `FE8_FORCE_PIC` CMake option:

```sh
export PATH=~/fe8-vita/.venv/bin:$PATH
cmake -B build-sdl -G Ninja -DFE8_HOST=sdl -DCMAKE_BUILD_TYPE=Release \
  -DFE8_FORCE_PIC=ON -DSDL_UNIX_CONSOLE_BUILD=ON \
  -DCMAKE_C_COMPILER=~/fe8-vita/zigcc -DCMAKE_CXX_COMPILER=~/fe8-vita/zigcxx \
  -DCMAKE_ASM_COMPILER=~/fe8-vita/zigcc \
  -DPython3_EXECUTABLE=~/fe8-vita/.venv/bin/python
ninja -C build-sdl -j3
```

`./build-desktop.sh sdl` wraps this (set `FE8_ZIG=1 FE8_CONSOLE=1`).

### Windows (MSYS2 UCRT64)

Open the **MSYS2 UCRT64** shell (`ucrt64.exe`) on 64-bit Windows and install
Clang, LLD, CMake, Ninja, Python 3 and Git:

```sh
pacman -S --needed git mingw-w64-ucrt-x86_64-{clang,lld,cmake,ninja,python}
pacman -S --needed mingw-w64-ucrt-x86_64-sdl3  # windowed build
```

CMake uses the shared SDL3 package when available and can fetch SDL3 from source
otherwise. The first SDL configure also fetches Dear ImGui and needs network
access to GitHub.

From the repo root in the same shell, set `rom` to the path to your own EU ROM.
The ROM is only needed at run time. Quote the path if it contains spaces.
For a USA ROM, use `-DFE8_REGION=us` and separate build directories.

```sh
rom='/c/path/to/fe8_eu.gba'  # replace with your ROM path

# Headless
cmake -S . -B build-headless-eu -G Ninja -DFE8_HOST=headless -DFE8_REGION=eu \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang \
  -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_ASM_COMPILER=clang
ninja -C build-headless-eu
./build-headless-eu/fe8_headless.exe --rom "$rom" --frames 600 \
  --dump-every 0 --save build-headless-eu/fe8_headless.sav

# SDL3 windowed app
cmake -S . -B build-eu -G Ninja -DFE8_HOST=sdl -DFE8_REGION=eu \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang \
  -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_ASM_COMPILER=clang
ninja -C build-eu
./build-eu/fe8.exe "$rom"
```

To launch the windowed app without a ROM argument, place `fe8_eu.gba` next to
`fe8.exe` (use `fe8_us.gba` for a USA build) or select your ROM in the file picker.
CMake copies `SDL3.dll` next to `fe8.exe` during the build.

### Windows: sdl2w frontend

The SDL3 host is being replaced by one built on
[sdl2w](https://github.com/benjamin-t-brown/sdl2w) and SDL2 (see
`docs/DESIGN-SDL2W-PORT.md`). It shows the software PPU's frame (the GPU
renderer comes in a later phase) with the full options menu, save states,
touch controls and widescreen. Install the SDL2
packages in the UCRT64 shell, then use the `windows` preset:

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-{SDL2,SDL2_image,SDL2_mixer,SDL2_ttf,SDL2_gfx}
export PATH=/c/progs/msys2/ucrt64/bin:$PATH
cmake --preset windows            # Release, EU, build-windows/
cmake --build build-windows
./build-windows/fe8.exe "$rom" [--frames N]   # --frames: quit after N frames
```

- `windows-harness` is the same with `FE8_TEST_HARNESS=ON` (`build-windows-harness/`).
- sdl2w is the bmin version (branch `fe8-bmin`) and comes with bmin through
  their classic headers and static libraries (`libsdl2w.a`, `libbmin.a`, built
  by CMake from the sources, headers staged under `<build>/sdl2w-bundle/include`;
  never the named modules). The presets use the development checkouts
  `FE8_SDL2W_DIR=C:/progs/sdl2w` (branch `fe8-bmin`) and
  `FE8_BMIN_DIR=C:/progs/bmin-e60f65b` (a bmin checkout at `e60f65b`). With
  either empty (`-DFE8_SDL2W_DIR= -DFE8_BMIN_DIR=`) CMake fetches that
  dependency at the commit pinned in CMakeLists.txt (override with `FE8_SDL2W_REV` / `FE8_BMIN_REV`). The
  sdl2w pin is the `fe8-bmin` head on GitHub (TODO(owner): repin to the merge
  commit once PR #3 is merged to main); the bmin pin is `e60f65b`.
- Dear ImGui is fetched at the same tag as the SDL3 build, with its SDL2 and
  SDL_Renderer backends compiled in (the options menu, `port/src/menu.cpp`).
- The SDL2 DLLs are delay-loaded and copied next to `fe8.exe`; the image is at
  `0x10000000` with ASLR and relocations off, as for the SDL3 build.

#### Desktop parity checklist (sdl2w host vs the SDL3 host)

Status on the sdl2w host (`port/src/host_sdl2w.cpp`, `port/src/menu.cpp`):
**Works**, or **Dropped by design** (second screen, device vibration, Android;
decided in `docs/DESIGN-SDL2W-PORT.md`). The menu opens with Esc, F1, a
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
| `[video]` `second_screen` | Dropped by design (read, kept and ignored) |
| `[game]` `skip_intro` | Works |
| `[rumble]` `gamepad`, `strength` | Works |
| `[rumble]` `device` | Dropped by design (read, kept and ignored) |
| `[audio]` `volume` | Works |
| `[input]` `touch_controls`, `touch_opacity`, `stick_deadzone`, `fast_forward_speed`, `fast_forward_toggle` | Works |
| `[keyboard]` bindings (a, b, select, start, right, left, up, down, r, l, fast_forward) | Works |
| `[gamepad]` bindings (button and/or stick axis; SDL3 button names still parse) | Works |
| `[touch]` layout (`up` ... `menu`) | Works |

Not part of the SDL3 host list but also on this host: the window is resizable
and auto widescreen follows its shape. ROM selection works as on the SDL3 host:
the ROM argument, the private copy in the settings folder and
`fe8_<region>.gba` next to the exe are tried first; if none is usable (or the
ROM is rejected) a "Choose your own ROM dump" screen opens the Windows Open
dialog (Enter, A, Start or a click browses; Esc or B quits; cancelling the
dialog stays on the screen). The picked file goes through the same hash check
and is cached as the private copy.
