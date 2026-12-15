/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifdef _WIN32
/* COFF groups sections by the name before '$' and sorts by the suffix.
 * Zero-byte labels bracket the $m contributions without changing their size.
 * Use the same section flags as the contributions, including uninitialized BSS.
 */
.macro fe8_bounds section, name, flags
    .section \section\()$a,"\flags"
    .globl __start_\name
__start_\name:
    .section \section\()$z,"\flags"
    .globl __stop_\name
__stop_\name:
.endm

fe8_bounds .fe8dat, fe8_data, dw
fe8_bounds .fe8bss, fe8_bss, bw
fe8_bounds .fe8st, fe8_state, dw
fe8_bounds .fe8ew, ewram_data, dw
fe8_bounds .fe8iw, iwram_data, dw

/* Keep LLD from dropping an empty IWRAM section and its symbols. The byte
 * follows the stop marker, so an empty IWRAM range still has size zero.
 */
.section .fe8iw$z,"dw"
    .byte 0
#endif
