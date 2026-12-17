#ifndef FE8_VITA_PROBE_H
#define FE8_VITA_PROBE_H

#include <stdint.h>

#define PROBE_EWRAM_SIZE 0x40000u
#define PROBE_EWRAM_ALIAS_OFFSET 0x1000u
#define PROBE_IWRAM_SIZE 0x8000u
#define PROBE_IWRAM_ALIAS_OFFSET 0x100u

extern unsigned char probe_ewram_storage[];
extern unsigned char probe_ewram_storage_end[];
extern unsigned char probe_ewram_alias[];
extern unsigned char probe_iwram_storage[];
extern unsigned char probe_iwram_storage_end[];
extern unsigned char probe_iwram_alias[];

/* Initialized pointer references, defined in pointer_init.c. */
extern uint32_t *const probe_ewram_ptr_init;
extern uint32_t *const probe_iwram_ptr_init;

/* Executable-code references, defined in pointer_init.c. */
uint32_t *probe_ewram_code_ref(void);
uint32_t *probe_iwram_code_ref(void);

#endif
