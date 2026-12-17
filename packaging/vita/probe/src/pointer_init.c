#include "probe.h"

/* Pointer initializers in a separate translation unit from main.c: the
 * aliases must survive as relocation-bearing pointer data. */
uint32_t *const probe_ewram_ptr_init = (uint32_t *)probe_ewram_alias;
uint32_t *const probe_iwram_ptr_init = (uint32_t *)probe_iwram_alias;

uint32_t *probe_ewram_code_ref(void)
{
    return (uint32_t *)probe_ewram_alias;
}

uint32_t *probe_iwram_code_ref(void)
{
    return (uint32_t *)probe_iwram_alias;
}
