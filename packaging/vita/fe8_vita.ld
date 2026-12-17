/* Vita linker fragment: collect the fe8_game archive's default data and BSS
 * into the sections the port's reset/save-state code brackets. GCC ignores
 * the Clang section pragmas in include/port/native.h, so the fe8_game target
 * is built with -fdata-sections and these input sections are gathered here.
 * Match only libfe8_game.a members: fe8_port, the Vita host and newlib/libc
 * objects keep their ordinary .data/.bss state outside the game reset ranges,
 * matching the native design where only game translation units get the
 * fe8_data/fe8_bss section pragmas.
 */
SECTIONS
{
  .fe8_data ALIGN(4) :
  {
    __start_fe8_data = .;
    *libfe8_game.a:*(.data.*)
    __stop_fe8_data = .;
  }
} INSERT BEFORE .data;

SECTIONS
{
  .fe8_state ALIGN(4) :
  {
    __start_fe8_state = .;
    *(fe8_state)
    __stop_fe8_state = .;
  }
} INSERT BEFORE .data;

SECTIONS
{
  .fe8_bss ALIGN(4) (NOLOAD) :
  {
    __start_fe8_bss = .;
    /* Ordered battle-animation image sheet scratch buffers (banim-ekrbattle.c). */
    *(.fe8_banim_sheet_a)
    *(.fe8_banim_sheet_b)
    *(.fe8_banim_sheet_c)
    *(.fe8_banim_sheet_d)
    /* Remaining fe8_game globals only; never fe8_port, host or newlib state. */
    *libfe8_game.a:*(.bss.*)
    *libfe8_game.a:*(COMMON)
    __stop_fe8_bss = .;
  }
} INSERT BEFORE .bss;
