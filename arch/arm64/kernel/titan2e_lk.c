// SPDX-License-Identifier: GPL-2.0
/*
 * Titan 2 Elite: take the firmware's memory layout from the bootloader.
 *
 * The kernel boots with its built-in device tree, but it is the bootloader
 * that places the carve-outs of the modem, CONNSYS, GPUEB, SCP and the secure
 * world, and it moves them between firmware versions. Its own device tree,
 * passed in x0, lists them as /reserved-memory/mblock-<n>-<name>. Read them
 * from there: keep Linux out of all of them, and correct the built-in nodes.
 * Those are found by the same name, or by the carve-out they give in
 * "unihertz,lk-region".
 */
#define pr_fmt(fmt) "titan2e-lk: " fmt

#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/libfdt.h>
#include <linux/memblock.h>
#include <linux/sizes.h>
#include <linux/string.h>

#include <asm/early_ioremap.h>
#include <asm/sections.h>

#include "titan2e_lk.h"

#define LK_MAX_REGIONS	96

struct lk_region {
	const char *name;	/* in lk_fdt */
	u64 base;
	u64 size;
};

static u8 lk_fdt[SZ_1M] __initdata __aligned(8);
static struct lk_region lk_regions[LK_MAX_REGIONS] __initdata;
static unsigned int lk_nregions __initdata;

/* The name behind "mblock-<n>-", NULL for any other node. */
static const char *__init lk_region_name(const char *name)
{
	if (!name || strncmp(name, "mblock-", 7))
		return NULL;
	name = strchr(name + 7, '-');
	return name && name[1] ? name + 1 : NULL;
}

/* Runs before memblock exists. Leaves lk_nregions at 0 if anything is odd. */
void __init titan2e_lk_read(phys_addr_t dt_phys)
{
	const __be32 *cells;
	int root, node, len;
	size_t size;

	if (!dt_phys || !IS_ALIGNED(dt_phys, 8))
		return;
	if (copy_from_early_mem(lk_fdt, dt_phys, sizeof(struct fdt_header)) ||
	    fdt_check_header(lk_fdt))
		return;
	/* The bootloader may leave free space at the end; it is not needed. */
	size = min_t(size_t, fdt_totalsize(lk_fdt), sizeof(lk_fdt));
	if (copy_from_early_mem(lk_fdt, dt_phys, size))
		return;
	fdt_set_totalsize(lk_fdt, size);
	if (fdt_check_header(lk_fdt))
		return;

	root = fdt_path_offset(lk_fdt, "/reserved-memory");
	if (root < 0 || fdt_address_cells(lk_fdt, root) != 2 ||
	    fdt_size_cells(lk_fdt, root) != 2)
		return;

	fdt_for_each_subnode(node, lk_fdt, root) {
		struct lk_region *r = &lk_regions[lk_nregions];
		const char *name = lk_region_name(fdt_get_name(lk_fdt, node, NULL));

		cells = fdt_getprop(lk_fdt, node, "reg", &len);
		if (!name || !cells || len != 4 * sizeof(*cells))
			continue;
		r->name = name;
		r->base = (u64)fdt32_to_cpu(cells[0]) << 32 | fdt32_to_cpu(cells[1]);
		r->size = (u64)fdt32_to_cpu(cells[2]) << 32 | fdt32_to_cpu(cells[3]);
		if (!r->size || r->base + r->size < r->base)
			continue;
		if (++lk_nregions == LK_MAX_REGIONS)
			break;
	}
}

/* The one region of that name; NULL if there is none or more than one. */
static const struct lk_region *__init lk_find(const char *name)
{
	const struct lk_region *found = NULL;
	unsigned int i;

	for (i = 0; i < lk_nregions; i++) {
		if (strcmp(lk_regions[i].name, name))
			continue;
		if (found)
			return NULL;
		found = &lk_regions[i];
	}
	return found;
}

/*
 * Correct the built-in tree, before anything has parsed it. A node named like
 * the bootloader's becomes its copy. One marked with "unihertz,lk-region" may
 * cover only the part a driver uses; its "emi-addr", if there is one, is what
 * conninfra programs.
 */
void __init titan2e_lk_fixup(void *fdt)
{
	const struct lk_region *r;
	const char *name, *prop;
	int node, len, ret;
	bool marked;
	const __be32 *cells;
	__be32 val[4];
	u64 old, size;

	if (!fdt || !lk_nregions) {
		pr_warn("no carve-outs from the bootloader, using the built-in ones\n");
		return;
	}
	for (node = fdt_next_node(fdt, -1, NULL); node >= 0;
	     node = fdt_next_node(fdt, node, NULL)) {
		name = fdt_getprop(fdt, node, "unihertz,lk-region", &len);
		marked = name && len > 1 && !name[len - 1];
		if (!marked)
			name = lk_region_name(fdt_get_name(fdt, node, NULL));
		if (!name)
			continue;
		r = lk_find(name);
		prop = "emi-addr";
		cells = fdt_getprop(fdt, node, prop, &len);
		if (!cells || len != 2 * sizeof(*cells)) {
			prop = "reg";
			cells = fdt_getprop(fdt, node, prop, &len);
			if (!cells || len != 4 * sizeof(*cells))
				cells = NULL;
		}
		if (!r || !cells) {
			/* "md_mem_usage" exists several times, others come and go. */
			if (marked)
				pr_warn("%s: not found, keeping the built-in address\n",
					name);
			continue;
		}
		old = (u64)fdt32_to_cpu(cells[0]) << 32 | fdt32_to_cpu(cells[1]);
		val[0] = cpu_to_fdt32(upper_32_bits(r->base));
		val[1] = cpu_to_fdt32(lower_32_bits(r->base));
		if (len == sizeof(val)) {
			size = (u64)fdt32_to_cpu(cells[2]) << 32 | fdt32_to_cpu(cells[3]);
			size = marked ? min(size, r->size) : r->size;
			val[2] = cpu_to_fdt32(upper_32_bits(size));
			val[3] = cpu_to_fdt32(lower_32_bits(size));
		}
		ret = fdt_setprop_inplace(fdt, node, prop, val, len);
		if (ret)
			pr_err("%s: %s\n", name, fdt_strerror(ret));
		else if (marked || old != r->base)
			pr_info("%s at %#llx%s\n", name, r->base,
				old == r->base ? "" : " (moved)");
	}
}

/*
 * Touching a carve-out is an external abort, even a speculative read through
 * the linear map. The built-in tree has fixed ones for the known versions; add
 * what this bootloader has reserved. pstore stays mapped, ramoops uses it.
 */
void __init titan2e_lk_reserve(void)
{
	u64 start = __pa_symbol(_text), end = __pa_symbol(_end);
	unsigned int i, n = 0;

	for (i = 0; i < lk_nregions; i++) {
		const struct lk_region *r = &lk_regions[i];

		if (!strcmp(r->name, "pstore"))
			continue;
		if (r->base < end && r->base + r->size > start) {
			pr_err("%s at %#llx overlaps the kernel\n", r->name, r->base);
			continue;
		}
		if (!memblock_mark_nomap(r->base, r->size))
			n++;
	}
	if (n)
		pr_info("%u carve-outs kept free\n", n);
}
