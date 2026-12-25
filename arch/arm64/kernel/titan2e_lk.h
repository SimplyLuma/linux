/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __ARM64_KERNEL_TITAN2E_LK_H
#define __ARM64_KERNEL_TITAN2E_LK_H

#include <linux/types.h>

#ifdef CONFIG_TITAN2E_BUILTIN_DTB
extern const char titan2e_dtb[];
void titan2e_lk_read(phys_addr_t dt_phys);
void titan2e_lk_fixup(void *fdt);
void titan2e_lk_reserve(void);
#else
static inline void titan2e_lk_fixup(void *fdt) { }
static inline void titan2e_lk_reserve(void) { }
#endif

#endif
