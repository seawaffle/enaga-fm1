/* SPDX-License-Identifier: GPL-3.0-only */
/* The virtual FM-1, as a rewritten firmware sees it (tools/rewrite.py): hardware addresses go through vfm1_io(),
 * the CPU's own instructions through the calls below. */
#pragma once
/* (plain unsigned int, the C674x's 32 bits: the firmware's units have the FM-1's uint32_t, the runtime GCC's) */

#ifdef __cplusplus
extern "C" {
#endif

/* The address to use for an FM-1 address: a peripheral's registers (after its model has run), the flash read in
 * place, or the FM-1's RAM at a fixed address. Any other address comes back unchanged. */
unsigned int vfm1_io(unsigned int addr);
#define VFM1_IO(a) vfm1_io((unsigned int)(a))

void vfm1_barrier(void);              /* csync, ssync, flushinv: a compiler barrier */
#define VFM1_BARRIER() vfm1_barrier()
void vfm1_cli(void);                  /* interrupts off */
void vfm1_sti(void);                  /* interrupts on */
void vfm1_idle(void);                 /* wait for an interrupt */
unsigned int vfm1_icfg_get(void);
void vfm1_icfg_set(unsigned int v);
void vfm1_unsupported(const char *what);
unsigned int vfm1_sp(void);               /* the stack pointer (sp, usp, ssp) */

#ifdef __cplusplus
}
#endif
