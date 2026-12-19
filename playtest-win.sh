#!/usr/bin/env bash
# Windows MSYS2 playtest helper for super-sacred-stones (RelWithDebInfo + gdb).
#
# Usage:
#   ./playtest-win.sh                         # run EU build-sdl2w-eu-dbg/fe8.exe under gdb (auto-trace on crash)
#   ./playtest-win.sh --us                    # run US build-sdl2w-us-dbg/fe8.exe under gdb
#   ./playtest-win.sh /path/to/rom.gba        # override ROM path
#   ./playtest-win.sh --rebuild               # reconfigure/rebuild debug build first
#   ./playtest-win.sh --interactive           # keep gdb interactive on crash
#   ./playtest-win.sh --no-gdb                # launch without gdb
set -euo pipefail

export PATH="/ucrt64/bin:$PATH"

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REGION="eu"
EU_ROM="/c/progs/msys2/tmp/opencode/rom/Fire Emblem - The Sacred Stones (Europe) (En,Fr,De,Es,It).gba"
US_ROM="/c/progs/msys2/tmp/opencode/rom/Fire Emblem - The Sacred Stones (USA, Australia).gba"

REBUILD=0
INTERACTIVE=0
USE_GDB=1
ROM_PATH=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --us)
            REGION="us"
            shift
            ;;
        --eu)
            REGION="eu"
            shift
            ;;
        --rebuild|-b)
            REBUILD=1
            shift
            ;;
        --interactive|-i)
            INTERACTIVE=1
            shift
            ;;
        --no-gdb)
            USE_GDB=0
            shift
            ;;
        -h|--help)
            sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            ROM_PATH="$1"
            shift
            ;;
    esac
done

BUILD_DIR="$REPO_ROOT/build-sdl2w-${REGION}-dbg"
EXE="$BUILD_DIR/fe8.exe"
LOG_FILE="$BUILD_DIR/last-playtest.log"
DEFAULT_ROM="$EU_ROM"
if [[ "$REGION" == "us" ]]; then
    DEFAULT_ROM="$US_ROM"
fi
ROM_PATH="${ROM_PATH:-$DEFAULT_ROM}"

if [[ ! -f "$ROM_PATH" ]]; then
    echo "ERROR: ROM not found: $ROM_PATH" >&2
    exit 1
fi

if [[ "$REBUILD" -eq 1 || ! -x "$EXE" ]]; then
    echo "=== Building RelWithDebInfo SDL frontend ($REGION) in $BUILD_DIR ==="
    cmake -S "$REPO_ROOT" -B "$BUILD_DIR" -G Ninja \
        -DFE8_HOST=sdl2w -DFE8_REGION="$REGION" -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_ASM_COMPILER=clang
    ninja -C "$BUILD_DIR" -j4
fi

echo "=== Launching $EXE ==="
echo "ROM: $ROM_PATH"
echo "Log: $LOG_FILE"

if [[ "$USE_GDB" -eq 0 ]]; then
    exec "$EXE" "$ROM_PATH"
fi

if [[ "$INTERACTIVE" -eq 1 ]]; then
    exec gdb -ex "run" --args "$EXE" "$ROM_PATH"
else
    # Runs at full speed; if a signal/segfault occurs, prints full backtrace,
    # faulting instructions, and registers, and mirrors output to last-playtest.log.
    gdb -batch \
        -ex "set pagination off" \
        -ex "run" \
        -ex "echo \n===== CRASH BACKTRACE =====\n" \
        -ex "bt 25" \
        -ex "echo \n===== DISASSEMBLY AT RIP =====\n" \
        -ex "x/5i \$rip" \
        -ex "echo \n===== REGISTERS =====\n" \
        -ex "info registers rip rsp rbp rax rbx rcx rdx rsi rdi r8 r9" \
        --args "$EXE" "$ROM_PATH" 2>&1 | tee "$LOG_FILE"
fi
