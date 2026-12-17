# Handoff: Windows port / build for `super-sacred-stones`

> **Current status:** The native Windows port is implemented. Use the [Windows
> build and run instructions](docs/DESKTOP.md#windows-msys2-ucrt64) for current
> commands. The original handoff below records the initial investigation.

## Goal
Build and run this fork locally on Windows (native, no emulator) using the provided EU ROM. The repo is a desktop recomp of *Fire Emblem: The Sacred Stones* (GBA) built on the `fireemblem8u` decomp + SDL3 frontend.

## Current state (what is already done)
- Repo cloned to `C:\progs\super-sacred-stones` from `https://github.com/benjamin-t-brown/super-sacred-stones.git`.
- EU ROM downloaded and extracted (user-provided URL) to:
  - `C:\progs\msys2\tmp\opencode\rom\Fire Emblem - The Sacred Stones (Europe) (En,Fr,De,Es,It).gba` (32,554,432 bytes)
  - Zip also present: `C:\progs\msys2\tmp\opencode\rom\fe8.zip`
- ROM SHA-1 verified: `51b166dcca231369d7f98000766746dd4b98839c` (matches `fe8_eu.sha1` / README EU entry).
- CMake configure **succeeded** on Windows using MSYS2 ucrt64 toolchain (see command below). Build **failed** on the first real blocker (`sys/mman.h`).
- No source changes were made to the repo (only this handoff doc added).

## Environment / tools available (this machine)
- Windows 11 Home, AMD64.
- MSYS2 ucrt64 tools present:
  - `cmake` = `/ucrt64/bin/cmake`
  - `ninja` = `/ucrt64/bin/ninja`
  - `clang` / `clang++` = `/ucrt64/bin/clang(.exe)` (Clang 22.1.7)
  - `lld` / `ld.lld` = `/ucrt64/bin/lld`
  - `gcc/g++` also present
  - `python3` = `/ucrt64/bin/python3` (CMake found Python 3.14.3)
- Repo docs target Linux/macOS/Android; there is no Windows support yet.

## Commands run

### Clone / ROM
```sh
cd /c/progs
git clone https://github.com/benjamin-t-brown/super-sacred-stones.git
mkdir -p /c/progs/msys2/tmp/opencode/rom && cd /c/progs/msys2/tmp/opencode/rom
curl -fL --retry 3 -o fe8.zip "https://files.pixelsaver1999.com/f/b28hgxmtwv/Fire%20Emblem%20-%20The%20Sacred%20Stones%20(Europe)%20(En%2CFr%2CDe%2CEs%2CIt).zip"
unzip -o fe8.zip
sha1sum "Fire Emblem - The Sacred Stones (Europe) (En,Fr,De,Es,It).gba"
# => 51b166dcca231369d7f98000766746dd4b98839c
```

### Configure (succeeded)
```sh
export PATH="/ucrt64/bin:$PATH"
cd /c/progs/super-sacred-stones
cmake -S . -B build-eu -G Ninja -DFE8_HOST=sdl -DFE8_REGION=eu -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_ASM_COMPILER=clang
```
Result: configured and generated `build-eu` (SDL3/ImGui fetch not required during configure; OpenMP not found, non-fatal).

### Build (failed)
```sh
export PATH="/ucrt64/bin:$PATH"
cd /c/progs/super-sacred-stones
ninja -C build-eu -j4
```
Failure:
```
[3/387] Building C object CMakeFiles/fe8_port.dir/port/src/gba_mem.c.obj
FAILED: ...
C:/progs/super-sacred-stones/port/src/gba_mem.c:11:10: fatal error: 'sys/mman.h' file not found
   11 | #include <sys/mman.h>
      |          ^~~~~~~~~~~~
1 error generated.
```

## Why this is non-trivial on Windows (core constraint)
This port relies on the GBA memory map living at **fixed hardware addresses** and the game image living at a **fixed low-4GB address**, because game code stores pointers in 32-bit fields (same model as GBA / the Android launcher). See `docs/PORT.md`, `CMakeLists.txt`, `port/src/gba_mem.c`.

- GBA regions mapped at fixed addresses (`port/src/gba_mem.c`): `EWRAM 0x02000000`, `IWRAM 0x03000000`, `IO 0x04000000`, `palette 0x05000000`, `VRAM 0x06000000`, `OAM 0x07000000`, `ROM 0x08000000`, `SRAM 0x0E000000`.
- Game image base: `FE8_IMAGE_BASE=0x10000000` (`CMakeLists.txt`).
- `port/data/hardware_symbols.txt` / generated absolute symbols assume those addresses.

This means the Windows port must preserve the fixed-address layout (not "just make it compile" by moving allocations).

## Files to change (minimum expected)

### 1) `port/src/gba_mem.c` (main blocker)
Current POSIX-only implementation uses:
- `#include <sys/mman.h>` / `sysconf(_SC_PAGESIZE)`
- `mmap(... MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE ...)`
- `munmap(...)` on failure
- `mprotect(gPortRom, sizeof(gPortRom), PROT_READ/PROT_READ|PROT_WRITE)`

Windows equivalent:
- `#include <windows.h>` (and maybe `memoryapi.h`/`sysinfoapi.h` via windows.h)
- page size via `GetSystemInfo(&si); si.dwPageSize`
- reserve+commit fixed range via `VirtualAlloc((void*)r->address, PageRound(r->size), MEM_RESERVE|MEM_COMMIT, PAGE_READWRITE)`; fail if returned address != requested.
- on partial failure, `VirtualFree(got, 0, MEM_RELEASE)` (or matching cleanup).
- ROM protect via `VirtualProtect(gPortRom, sizeof(gPortRom), readOnly ? PAGE_READONLY : PAGE_READWRITE, &old)`.

Keep behavior identical: map every region at its exact address; round up to page size; protect ROM read-only after load (`Port_ProtectRom`).

Also note `port/src/android_launcher.c` uses mmap but is Android-only (guarded by Android build path) — no Windows action needed.

### 2) `CMakeLists.txt` (Windows link/image-base/ASLR flags)
Relevant spots:
- `set(FE8_IMAGE_BASE "0x10000000" ...)` (line ~20)
- `fe8_low_image(target)` (line ~152): non-Android currently sets `POSITION_INDEPENDENT_CODE OFF` and links with `-no-pie -fuse-ld=lld "-Wl,--image-base=${FE8_IMAGE_BASE}"`.
- Non-Android game/port libs get `-fno-pic -fno-pie` unless `FE8_FORCE_PIC=ON` (line ~167+).

For Windows/MinGW-clang+lld, likely needed:
- keep fixed image base: `-Wl,--image-base=${FE8_IMAGE_BASE}` (lld mingw supports PE image base).
- disable ASLR / high-entropy VA so fixed addresses are reliable: `-Wl,--disable-dynamicbase -Wl,--disable-high-entropy-va` (verify for lld-mingw; MSVC equivalents are `/DYNAMICBASE:NO /HIGHENTROPYVA:NO`).
- keep `-fuse-ld=lld` if using clang/lld.
- re-evaluate `-no-pie -fno-pic -fno-pie` on Windows (MinGW PE differs from ELF). If clang rejects, gate by platform.
- ensure executable is 64-bit but linked low (image base below 4GB) — this is required by the pointer-truncation model.

### 3) Small portability includes (likely minor)
- `port/src/host_headless.c` includes `sys/stat.h` (line ~26). MinGW usually provides it; confirm on ucrt64 clang. If needed, guard.
- Check for other POSIX-only headers/usages in `port/src/*.c` (`unistd.h`, `sys/*`, `nanosleep`, etc.). Quick scan showed only mmap-related POSIX usage in `gba_mem.c`/`android_launcher.c` and `sys/stat.h` in `host_headless.c`; SDL code uses SDL APIs.

### 4) Runtime/ROM-path conveniences (optional)
- `README.md`/desktop docs mention `fe8_us.gba`/`fe8_eu.gba` next to exe or picker; `--rom` supported by headless. For this local test, pass ROM path explicitly.

## Suggested implementation plan
1. Add Windows implementation in `port/src/gba_mem.c` with `#ifdef _WIN32` (keep POSIX path intact for Linux/Android/desktop Unix).
2. Adjust CMake Windows link flags in `fe8_low_image()` and the `FE8_CODE_MODEL_FLAGS`/PIC handling for MinGW/Windows. Preserve existing Linux behavior.
3. Build headless first (fastest smoke test, no window focus issues):
   ```sh
   export PATH="/ucrt64/bin:$PATH"
   cmake -S . -B build-headless-eu -G Ninja -DFE8_HOST=headless -DFE8_REGION=eu -DCMAKE_BUILD_TYPE=Release \
     -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_ASM_COMPILER=clang
   ninja -C build-headless-eu -j4
   ./build-headless-eu/fe8_headless --rom "/c/progs/msys2/tmp/opencode/rom/Fire Emblem - The Sacred Stones (Europe) (En,Fr,De,Es,It).gba" --frames 600 --dump-every 60 --out /tmp/fe8-win-frames
   ```
4. Then build SDL frontend:
   ```sh
   cmake -S . -B build-eu -G Ninja -DFE8_HOST=sdl -DFE8_REGION=eu -DCMAKE_BUILD_TYPE=Release \
     -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_ASM_COMPILER=clang
   ninja -C build-eu -j4
   ./build-eu/fe8.exe "/c/progs/msys2/tmp/opencode/rom/Fire Emblem - The Sacred Stones (Europe) (En,Fr,De,Es,It).gba"
   ```
5. Verify the fixed mappings actually land at requested addresses (log/add asserts if needed). If `VirtualAlloc` fails for `0x02000000` / `0x08000000` / image base, the EXE may need different PE options (no ASLR, fixed base, maybe linked as console subsystem doesn't matter) or to avoid conflicting allocations.

## Risks / unknowns
- **Biggest risk:** Windows process address space/layout may conflict with required fixed addresses (`0x02000000` etc.) or the low image base, especially with ASLR/high-entropy VA enabled. Must disable dynamic base/high-entropy VA on the executable and confirm `VirtualAlloc` can reserve those ranges.
- **32-bit pointer truncation model:** code assumes pointers fit in 32-bit GBA-sized fields and image/data below 4GB. Build must remain x86_64 but with low image base / low mappings; do not produce a build where runtime pointers exceed 32-bit.
- **Toolchain choice:** used MSYS2 ucrt64 clang+lld (configure worked). MSVC would need different flags/project handling; mingw-clang/lld is the path of least resistance here.
- **SDL3 on Windows:** CMake will fetch/build SDL3 if not found; first build may take a while and needs network/git. The configure already reached generation; dependencies may be fetched during build/configure as needed.
- **No game data in repo:** ROM is required at runtime; never commit ROM.
- **Android launcher / other POSIX code:** leave untouched; guard Windows changes with `_WIN32`.

## Useful reference files
- `README.md`, `docs/DESKTOP.md`, `docs/PORT.md` (port/memory model)
- `CMakeLists.txt` (build, image base, symbol generation, compile flags)
- `port/src/gba_mem.c` (blocker)
- `port/src/main.c` (`Port_Main` / ROM load / memory map / frame loop)
- `port/src/host_sdl.c`, `port/src/host_headless.c` (frontends)
- `port/include/port.h` (host interface)
- `port/src/android_launcher.c` (shows fixed-low-address reservation concept)
- `build-desktop.sh` (Unix wrapper; Windows should use cmake/ninja directly)

## Definition of done
- `build-headless-eu/fe8_headless.exe` (or equivalent) builds on Windows and runs ~600 frames against the EU ROM without crashing; optional frame dumps show title/menu progression.
- `build-eu/fe8.exe` builds and launches the SDL window, loads the EU ROM, and reaches title screen.
- Existing Linux/Android build behavior remains unchanged (POSIX paths still compile).
