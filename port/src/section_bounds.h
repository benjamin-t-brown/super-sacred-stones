// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef FE8_SECTION_BOUNDS_H
#define FE8_SECTION_BOUNDS_H

// ELF linkers synthesize these bounds. On PE they come from section_bounds.S.
extern unsigned char __start_fe8_data[];
extern unsigned char __stop_fe8_data[];
extern unsigned char __start_fe8_bss[];
extern unsigned char __stop_fe8_bss[];
extern unsigned char __start_fe8_state[];
extern unsigned char __stop_fe8_state[];

// The RAM sections may be empty. PE still defines both markers for each one.
#ifdef _WIN32
#define FE8_OPTIONAL_SECTION
#else
#define FE8_OPTIONAL_SECTION __attribute__((weak))
#endif
extern unsigned char __start_ewram_data[] FE8_OPTIONAL_SECTION;
extern unsigned char __stop_ewram_data[] FE8_OPTIONAL_SECTION;
extern unsigned char __start_iwram_data[] FE8_OPTIONAL_SECTION;
extern unsigned char __stop_iwram_data[] FE8_OPTIONAL_SECTION;
#undef FE8_OPTIONAL_SECTION

#endif
