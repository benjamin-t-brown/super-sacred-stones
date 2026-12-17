#ifndef PORT_NATIVE_H
#define PORT_NATIVE_H

/*
 * fe8 native port: force-included in every game translation unit of the
 * native build (see CMakeLists.txt).
 */

/* The decomp uses inline assembly only to make agbcc emit matching code
 * (register pinning, scheduling barriers). None of it is needed natively. */
#define asm(...)

/* agbcc knows memcpy/memset/strlen... as builtins without a declaration. */
#include <string.h>

/* Every game global goes in two sections the port can find (save states and
 * soft reset copy them as a block): __start_fe8_data/__stop_fe8_data... */
#ifdef _WIN32
#define FE8_GAME_SECTIONS _Pragma("clang section bss = \".fe8bss$m\" data = \".fe8dat$m\"")
FE8_GAME_SECTIONS
#elif defined(FE8_VITA)
/* GCC ignores the Clang section pragma. fe8_game is compiled with
 * -fdata-sections and packaging/vita/fe8_vita.ld gathers only
 * libfe8_game.a's .data.* / .bss.* / COMMON input sections into the
 * fe8_data / fe8_bss sections, leaving port, host and libc state out. */
#else
#pragma clang section bss = "fe8_bss" data = "fe8_data"
#endif

#endif /* PORT_NATIVE_H */
