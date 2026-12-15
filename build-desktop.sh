#!/bin/sh
# Build the desktop port: SDL3 frontend ("sdl", default) or the headless test
# host ("headless").
#
#   ./build-desktop.sh [sdl|headless] [build-dir]
#
# Environment overrides:
#   FE8_CC, FE8_CXX, FE8_ASM   compilers to use instead of cmake's default
#   FE8_ZIG=1                  use zig cc (adds -DFE8_FORCE_PIC=ON)
#   FE8_CONSOLE=1              build SDL3 without X11/Wayland (-DSDL_UNIX_CONSOLE_BUILD=ON)
#   FE8_REGION=eu|us           ROM region of the build (upstream default: us)
#   FE8_EXTRA_CMAKE="..."      extra cmake arguments
set -eu

host="${1:-sdl}"
case "$host" in
    sdl|headless) ;;
    *) echo "usage: $0 [sdl|headless] [build-dir]" >&2; exit 2 ;;
esac
dir="${2:-build-$host}"
root="$(cd "$(dirname "$0")" && pwd)"

if [ "${FE8_ZIG:-0}" = 1 ] && [ -z "${FE8_CC:-}" ]; then
    zigcc="$root/../zigcc"
    zigcxx="$root/../zigcxx"
    if [ ! -x "$zigcc" ]; then
        echo "FE8_ZIG=1: expected $zigcc (see docs/DESKTOP.md)" >&2
        exit 1
    fi
    FE8_CC="$zigcc"
    FE8_CXX="$zigcxx"
    FE8_ASM="$zigcc"
fi

set -- -G Ninja -DFE8_HOST="$host" -DCMAKE_BUILD_TYPE=Release
if [ -n "${FE8_CC:-}" ]; then set -- "$@" -DCMAKE_C_COMPILER="$FE8_CC"; fi
if [ -n "${FE8_CXX:-}" ]; then set -- "$@" -DCMAKE_CXX_COMPILER="$FE8_CXX"; fi
if [ -n "${FE8_ASM:-}" ]; then set -- "$@" -DCMAKE_ASM_COMPILER="$FE8_ASM"; fi
if [ "${FE8_ZIG:-0}" = 1 ]; then set -- "$@" -DFE8_FORCE_PIC=ON; fi
if [ "${FE8_CONSOLE:-0}" = 1 ]; then set -- "$@" -DSDL_UNIX_CONSOLE_BUILD=ON; fi
if [ -n "${FE8_REGION:-}" ]; then set -- "$@" -DFE8_REGION="$FE8_REGION"; fi
if [ -n "${FE8_EXTRA_CMAKE:-}" ]; then
    # shellcheck disable=SC2086
    set -- "$@" $FE8_EXTRA_CMAKE
fi

cmake -S "$root" -B "$root/$dir" "$@"
ninja -C "$root/$dir"
echo "built: $root/$dir"
