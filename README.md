<p align="center">
  <img src="docs/images/logo.png" alt="Fire Emblem: The Sacred Stones Recomp" width="70%">
</p>

<h1 align="center">fire-emblem-ss-recomp</h1>

<p align="center">
  <b>Fire Emblem: The Sacred Stones, running natively on Windows PC.</b><br>
  No emulator: the game's own C code, compiled for your device, with save states, touch controls and video options.
</p>

<p align="center">
  <a href="https://github.com/kalasyan/fire-emblem-ss-recomp/actions/workflows/build.yml"><img src="https://github.com/kalasyan/fire-emblem-ss-recomp/actions/workflows/build.yml/badge.svg" alt="Build"></a>
  <img src="https://img.shields.io/badge/platform-Windows-blue" alt="Platforms">
  <img src="https://img.shields.io/badge/region-EU%20%7C%20US-green" alt="Regions">
  <img src="https://img.shields.io/badge/built%20with-C%20%2B%20SDL2%20%2B%20sdl2w-orange" alt="C + SDL2 + sdl2w">
  <img src="https://img.shields.io/badge/license-GPL--3.0-lightgrey" alt="License">
</p>

---

> ### Super Sacred Stones (fork)
> This repository is a fork of
> [kalasyan/fire-emblem-ss-recomp](https://github.com/kalasyan/fire-emblem-ss-recomp)
> (itself built on the
> [fireemblem8u](https://github.com/FireEmblemUniverse/fireemblem8u) decompilation).
> It adds a desktop development setup — prerequisites, build/run commands, the
> headless test host, code map, and where game data comes from — in
> [`docs/DESKTOP.md`](docs/DESKTOP.md), plus a small x86-64 codegen fix for
> clang/zig builds (`FE8_FORCE_PIC`, full `-mno-sse*`). See
> `build-desktop.sh` for one-command builds. No game data is included.

## ✨ What is this?

**fire-emblem-ss-recomp** turns *Fire Emblem: The Sacred Stones* (GBA) into a
native app for Windows PC (Linux, the PS Vita and the web follow). It is built from the
[fireemblem8u](https://github.com/FireEmblemUniverse/fireemblem8u)
decompilation: the game code is compiled as C for the device, with a platform
layer built on SDL2 and [sdl2w](https://github.com/benjamin-t-brown/sdl2w)
(see [docs/DESIGN-SDL2W-PORT.md](docs/DESIGN-SDL2W-PORT.md)).

The graphics, maps, text and music are read from **your own ROM** at startup,
so the repository and its builds contain no game data.

> 🤖 **AI notice:** this project was developed with the help of AI tools
> (Anthropic's Claude), which wrote most of the code and documentation under
> my direction and review.

## 📸 Screenshots

<p align="center">
  <img src="docs/images/gameplay-1.png" width="49%" alt="Battle animation">
  <img src="docs/images/gameplay-2.png" width="49%" alt="Level up">
  <img src="docs/images/gameplay-3.png" width="49%" alt="Combat forecast">
  <img src="docs/images/gameplay-4.png" width="49%" alt="Dialogue">
</p>

## 🎮 Features

- 🎮 **Touch gamepad** you can rearrange and resize, and full gamepad support with rumble.
- 🖼️ **Widescreen:** more of the battle map on the sides instead of black
  bars (Auto, 16:10, 16:9 or 2:1). The game itself doesn't change; menus,
  battle scenes and cutscenes stay 3:2 in the middle.
- 💾 **Quick saves:** 4 slots with thumbnail (`F5` / `F8`), on top of the normal in-game save.
- 🎨 **Video options:** LCD grid or CRT scanlines filter, smooth or integer scaling, VSync.
- 🌊 **Smoothness options:** match the game speed to 60/120 Hz displays, or frame blending for 90/144 Hz.
- 📳 **Rumble** on every hit in battle, on gamepads.
- ⏩ **Fast-forward** (x2 to x10, hold or toggle).
- 🎮 **Keyboard and gamepad** with remappable buttons.
- 🌍 **Europe and USA** builds. The European version keeps its five languages.
- 🔊 **The original sound engine**, compiled from the decompilation.
- 🚫 **No BIOS and no emulator needed.**

## 📊 Status

- Tested on PC with the European ROM:
  - the whole prologue, compared frame by frame with mGBA (same dialogue,
    combat, damage and level-ups);
  - every chapter of both routes, the Tower of Valni and the Lagdou Ruins,
    started directly and played with random input to find crashes;
  - menus, saving, battle animations and quick saves.
- The US build compiles, but has not been tested with a US ROM yet.

## 💽 You need your own ROM

Each build only accepts its own region's ROM:

| Region | File | SHA-1 |
|---|---|---|
| EU | Fire Emblem - The Sacred Stones (Europe) (En,Fr,De,Es,It) | `51b166dcca231369d7f98000766746dd4b98839c` |
| US | Fire Emblem - The Sacred Stones (USA) | `c25b145e37456171ada4b0d440bf88a19f4d509f` |

## 🚀 Running (Windows)

Build it as described in [docs/DESKTOP.md](docs/DESKTOP.md) (MSYS2 UCRT64,
`cmake --preset windows`), then run `fe8.exe` and pick your ROM when it asks.
Prebuilt releases and other platform packages are not available while the
port to sdl2w is in progress.

Settings, saves and quick saves live in the per-user data folder.

## 🕹️ Controls

> 💡 The **options menu** pauses the game and opens with **Esc** (or **F1**,
> **Select+Start** on a gamepad, the menu button on touch screens). From there
> you can remap every button, manage quick saves, change the video filter,
> set the fast-forward speed and edit the touch controls.

| GBA | Keyboard |
| --- | --- |
| A / B | X / Z |
| L / R | A / S |
| Start / Select | Enter / Backspace |
| D-pad | arrow keys |
| Fast-forward | Tab |
| Quick save / load | F5 / F8 |
| Fullscreen | F11 |

## 🔨 Building from source

### PC (Windows)

You need MSYS2 UCRT64 with clang, lld, CMake 3.22+, Ninja, Python 3 and the
SDL2 packages (SDL2, SDL2_image, SDL2_mixer, SDL2_ttf, SDL2_gfx). Dear ImGui,
sdl2w and bmin are downloaded automatically (or taken from local checkouts).

```sh
export PATH=/c/progs/msys2/ucrt64/bin:$PATH
cmake --preset windows
cmake --build build-windows
./build-windows/fe8.exe [path/to/rom.gba]
```

Without a path, the program looks for `fe8_eu.gba` / `fe8_us.gba` next to the
executable or opens a file picker, and remembers the ROM afterwards.
`-DFE8_HOST=headless` builds `fe8_headless`, a windowless version for testing
that dumps screenshots.

### Testing

[docs/PORT.md](docs/PORT.md) explains how the port works and the `FE8_WARP`
mode, which starts a new game on any chapter. That is how every chapter has
been tested without playing up to it.

### GBA ROM (decompilation)

The tree is still the fireemblem8u decompilation, and the port's changes to
the game code are under `#ifdef PLATFORM_PC`. The instructions for building
the original GBA ROM are in [docs/UPSTREAM_README.md](docs/UPSTREAM_README.md).

## 🙏 Credits and licenses

- Decompilation: [FireEmblemUniverse/fireemblem8u](https://github.com/FireEmblemUniverse/fireemblem8u)
  and its contributors ([FE Decomp Portal](https://laqieer.github.io/fe-decomp-portal/)).
- Port layer: GPL-3.0 ([port/LICENSE](port/LICENSE)).
- Software PPU: [Project Picori](https://github.com/999sian/tmc).
- Sister projects: [metroid-zm-recomp](https://github.com/kalasyan/metroid-zm-recomp)
  (Metroid: Zero Mission) and [metroid-fs-recomp](https://github.com/kalasyan/metroid-fs-recomp)
  (Metroid Fusion).

Fire Emblem is a trademark of Nintendo and Intelligent Systems. This project is
not affiliated with them and does not distribute any game data.
