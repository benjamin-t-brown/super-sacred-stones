/* Standalone VitaSDK probe: section-relative GBA region backing storage.
 *
 * Each region gets its own aligned, loadable ELF section. The storage symbol
 * sits at the start of the section and the alias symbol sits at a nonzero
 * offset inside the same section, mirroring how the game port will generate
 * section-relative aliases for fixed GBA bus addresses.
 */

    .syntax unified

    .section .fe8_ewram,"aw",%progbits
    .balign 4096
    .global probe_ewram_storage
    .type probe_ewram_storage, %object
probe_ewram_storage:
    .space 0x40000          /* representative 256 KiB EWRAM-sized backing */
    .size probe_ewram_storage, 0x40000

    .global probe_ewram_storage_end
    .type probe_ewram_storage_end, %object
probe_ewram_storage_end:
    .size probe_ewram_storage_end, 0

    .global probe_ewram_alias
    .set probe_ewram_alias, probe_ewram_storage + 0x1000
    .type probe_ewram_alias, %object
    .size probe_ewram_alias, 4

    .section .fe8_iwram,"aw",%progbits
    .balign 256
    .global probe_iwram_storage
    .type probe_iwram_storage, %object
probe_iwram_storage:
    .space 0x8000           /* representative 32 KiB IWRAM-sized backing */
    .size probe_iwram_storage, 0x8000

    .global probe_iwram_storage_end
    .type probe_iwram_storage_end, %object
probe_iwram_storage_end:
    .size probe_iwram_storage_end, 0

    .global probe_iwram_alias
    .set probe_iwram_alias, probe_iwram_storage + 0x100
    .type probe_iwram_alias, %object
    .size probe_iwram_alias, 4
