/* SPDX-License-Identifier: GPL-2.0-only */

#include <linux/linkage.h>

	.section ".init.rodata", "a"
	/* Keep the blob inside one 2 MiB block of the uncompressed Image. */
	.balign 0x200000
SYM_DATA_START(__luma_embedded_dtb_start)
	.incbin LUMA_EMBEDDED_DTB
SYM_DATA_END(__luma_embedded_dtb_start)

	.globl __luma_embedded_dtb_end
__luma_embedded_dtb_end:
	.balign 8
