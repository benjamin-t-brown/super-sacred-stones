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

### Windows: sdl2w frontend (in progress)

The SDL3 host is being replaced by one built on
[sdl2w](https://github.com/benjamin-t-brown/sdl2w) and SDL2 (see
`docs/DESIGN-SDL2W-PORT.md`). So far it opens an sdl2w window and shows the
software PPU's frame (no menu, audio or save states yet). Install the SDL2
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
  SDL_Renderer backends compiled in (not used yet).
- The SDL2 DLLs are delay-loaded and copied next to `fe8.exe`; the image is at
  `0x10000000` with ASLR and relocations off, as for the SDL3 build.

## 3. Headless host: fast test loop without a window

```sh
cmake -B build-headless -G Ninja -DFE8_HOST=headless -DCMAKE_BUILD_TYPE=Release
ninja -C build-headless
./build-headless/fe8_headless --rom path/to/rom.gba --frames 600 --dump-every 60 --out frames
```

Options: `--frames N`, `--dump-every K` (PPM screenshots), `--out DIR`,
`--save FILE`, `--press FRAME:KEYS:LEN` (keys `A B s S R L U D r l`),
`--width W` (e.g. 284 = 16:9 widescreen, 320 = 2:1), `--screen2 1|2|3`
(battle map / unit+forecast / army list canvas), `--touch2 FRAME:X:Y[:LEN]`,
`--state-save/--state-load`, `--dump-mem FRAME:FILE`, `--wav FILE`.
`FE8_WARP=<chapter index>` starts a new game on that chapter.
`fe8_pacing_test` (built alongside) exercises the audio/frame pacing math.

## 4. Where the code is

| Path | What |
|---|---|
| `src/*.c` | **The game** — decompiled C: battle/map/menus/events/AI/items/… (readable, mostly named) |
| `include/` | Game headers, structs, constants |
| `data/`, `graphics/`, `sound/`, `texts/` | Original data/build inputs for the GBA ROM build (not used by the desktop build — see below) |
| `port/game/*.c` | Game-side hooks for the port: RAM symbols, ROM procs, widescreen frame export, second-screen state export, sound FIFO |
| `port/src/*.c` | Platform layer: `frame.c` (VBlank/scanline loop), `apu.c` (sound), `bios.c`, `dma.c`, `gba_mem.c`, `savestate.c`, `widescreen.c`, `second_screen.c`, `rumble.c`, `pacing.c`, `config.c`, and hosts `host_sdl.c` / `host_headless.c` / `main.c` |
| `port/ppu/` | VirtuaPPU software renderer (GBA PPU → ABGR8888 frame) |
| `port/include/port.h` | Host interface (what a new frontend has to implement) |
| `tools/port/` | Build generators: absolute ROM/RAM symbols, GBA→native function table, symbol dumpers |
| `docs/PORT.md` | How the port works (memory, ROM data, widescreen, savestates, second screen) |

### Important: where game data comes from

The desktop port compiles game **code** from `src/` but reads all game **data**
from your ROM, mapped at its GBA address (`0x08000000`), because on 64-bit
hosts GBA structs with 32-bit pointers cannot be compiled as-is. The C data
tables (`src/data_items.c`, `data_characters.c`, `data_classes.c`,
`events_*.c`, …) are excluded from the desktop build for that reason — see the
`list(FILTER FE8_GAME_SOURCES EXCLUDE REGEX ...)` in `CMakeLists.txt`
(`port/data/rom_symbols_us.txt` maps every symbol to its ROM address).

Practical consequences for modding:

- **Logic / behaviour / text / UI, widescreen, touch, menus, new features:** edit
  `src/*.c`, `port/game/*.c`, `port/src/*.c`, headers; rebuild. This is the
  normal workflow and is unchanged by the note above.
- **Data tables (unit stats, item stats, supports, event scripts) and raw
  assets (maps, sprites, music):** edited copies must reach the game through the
  ROM, or the build has to be changed to compile the C data (a 32-bit target
  like the planned Vita build makes those structs layout-identical to GBA; on
  64-bit desktop the pointer-bearing tables need the `GBA_GET` treatment).
  Nothing stops adding a runtime override hook in `port/game/` that copies a
  modded table over the ROM data at startup — a good first follow-up.

### First things to try changing

- Unit/class growths & caps: `src/data_characters.c`-equivalent tables live in
  the ROM; logic that consumes them is in `src/bmunit.c` / `src/bm*.c`.
- Battle formulas: `src/bmbattle.c`, `src/banim*.c`.
- Text: the ROM's message table (`gMsgTable`) is read in place; see
  `include/port/msg_id.h` and `src/msg_data.c` for message IDs.
- Widescreen: `port/game/widescreen_game.c` + `port/src/widescreen.c`
  (`docs/PORT.md` §Widescreen).
- Touch pad layout & options menu: `port/src/host_sdl.c`, `port/src/config.c`,
  `port/src/menu.cpp`.
- Headless regression checks: `fe8_headless` scripted runs (frame dumps) —
  compare before/after a change.

## 5. Incremental rebuilds

After the first build, editing one `.c` file and running `ninja -C build` only
recompiles that file and relinks (~seconds). `ninja -C build -t clean <file>`
forces a single file; `ninja -C build -n` shows what would rebuild.

## 6. License / provenance

Game code: the fireemblem8u decompilation (no license file in the repo; treat
as a community research project — do not redistribute game data). Port layer:
GPL-3.0-or-later (see `port/LICENSE` and the upstream repo). This fork adds
`FE8_FORCE_PIC`, docs and scripts only.
