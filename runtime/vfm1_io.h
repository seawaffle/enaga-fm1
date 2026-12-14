/* SPDX-License-Identifier: GPL-3.0-only */
/* The virtual FM-1, as a rewritten firmware sees it (tools/rewrite.py): hardware addresses go through vfm1_io(),
 * the CPU's own instructions through the calls below. */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The address to use for an FM-1 address: a peripheral's registers (after its model has run), the flash read in
 * place, or the FM-1's RAM at a fixed address. Any other address comes back unchanged. */
uintptr_t vfm1_io(uint32_t addr);
#define VFM1_IO(a) vfm1_io((uint32_t)(uintptr_t)(a))

void vfm1_barrier(void);              /* csync, ssync, flushinv: a compiler barrier */
#define VFM1_BARRIER() vfm1_barrier()
void vfm1_cli(void);                  /* interrupts off */
void vfm1_sti(void);                  /* interrupts on */
void vfm1_idle(void);                 /* wait for an interrupt */
uint32_t vfm1_icfg_get(void);
void vfm1_icfg_set(uint32_t v);
void vfm1_unsupported(const char *what);
uint32_t vfm1_sp(void);               /* the stack pointer (sp, usp, ssp) */

#ifdef __cplusplus
}
#endif
