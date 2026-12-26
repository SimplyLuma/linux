// SPDX-License-Identifier: GPL-2.0-only
/* Luma boot handover: retain firmware-owned RAM without importing Android
 * device bindings. Only validated provisioned WLAN and Bluetooth addresses
 * are handed over as native properties; other identifiers remain excluded.
 * Provenance: live bootloader FDT from CP41.260814.003.B1, audited against
 * the native DT and /proc/iomem. All work is bounded by the arm64 FDT limit.
 */
#include <linux/init.h>
#include <linux/etherdevice.h>
#include <linux/hex.h>
#include <linux/kernel.h>
#include <linux/libfdt.h>
#include <linux/memblock.h>
#include <linux/of.h>
#include <linux/of_fdt.h>
#include <asm/memory.h>
#include <asm/sections.h>
#include "luma_embedded_fdt.h"

/* Preserve authentic provisioned radio addresses. The vendor consumes
 * /chosen/config; expose only the validated addresses through standard
 * native OF properties instead of importing the entire private subtree.
 */
static int __init luma_import_address(const void *original,
		const char *source_property, const char *node_path,
		const char *native_property, bool reverse)
{
	struct device_node *node;
	struct property *prop;
	const char *text;
	u8 mac[ETH_ALEN];
	int chosen, len, ret;

	chosen = fdt_path_offset(original, "/chosen/config");
	if (chosen < 0)
		return -ENOENT;
	text = fdt_getprop(original, chosen, source_property, &len);
	if (!text || len != 18 || text[17] || !mac_pton(text, mac) ||
	    !is_valid_ether_addr(mac) || is_local_ether_addr(mac))
		return -EINVAL;
	if (reverse) {
		swap(mac[0], mac[5]);
		swap(mac[1], mac[4]);
		swap(mac[2], mac[3]);
	}
	node = of_find_node_by_path(node_path);
	if (!node)
		return -ENODEV;
	prop = kzalloc(sizeof(*prop), GFP_KERNEL);
	if (!prop) {
		of_node_put(node);
		return -ENOMEM;
	}
	prop->name = kstrdup(native_property, GFP_KERNEL);
	prop->value = kmemdup(mac, ETH_ALEN, GFP_KERNEL);
	prop->length = ETH_ALEN;
	OF_MARK_DYNAMIC(prop);
	ret = (!prop->name || !prop->value) ? -ENOMEM :
		of_update_property(node, prop);
	of_node_put(node);
	if (ret) {
		kfree(prop->name);
		kfree(prop->value);
		kfree(prop);
	}
	return ret;
}

int __init luma_import_wlan_address(const void *original)
{
	return luma_import_address(original, "wlan_mac1", "/wlan",
					"local-mac-address", false);
}

int __init luma_import_bluetooth_address(const void *original)
{
	/* Bluetooth's standard local-bd-address uses least-significant byte
	 * first, unlike the bootloader's conventional colon-separated text.
	 */
	return luma_import_address(original, "bt_addr", "/bluetooth",
					"local-bd-address", true);
}

/* The Pixel Wi-Fi/BT drivers pick region- and revision-specific firmware files
 * from the hardware stage/revision in /chosen/plat and the SKU in
 * /chosen/config. Copy only those (never the IMEIs, serials or other per-unit
 * data the bootloader also puts there: /proc/device-tree is world-readable)
 * into native /chosen/plat and /chosen/config nodes, if the board's DT
 * declares them.
 */
static int __init luma_copy_props(const void *original, const char *path,
				  const char *const *names)
{
	struct device_node *node;
	int src, n = 0;

	src = fdt_path_offset(original, path);
	if (src < 0)
		return -ENOENT;
	node = of_find_node_by_path(path);
	if (!node)
		return -ENODEV;
	for (; *names; names++) {
		struct property *prop;
		const void *val;
		int len;

		val = fdt_getprop(original, src, *names, &len);
		if (!val || len <= 0 || len > 64 || of_find_property(node, *names, NULL))
			continue;
		prop = kzalloc(sizeof(*prop), GFP_KERNEL);
		if (!prop)
			break;
		prop->name = kstrdup(*names, GFP_KERNEL);
		prop->value = kmemdup(val, len, GFP_KERNEL);
		prop->length = len;
		OF_MARK_DYNAMIC(prop);
		if (!prop->name || !prop->value || of_add_property(node, prop)) {
			kfree(prop->name);
			kfree(prop->value);
			kfree(prop);
			continue;
		}
		n++;
	}
	of_node_put(node);
	return n;
}

int __init luma_import_board_info(const void *original)
{
	/* product + stage/major/minor/variant compose the CDT the AoC sensor registry filters on */
	static const char *const plat[] = { "product", "stage", "major", "minor", "variant", NULL };
	static const char *const config[] = { "sku", NULL };
	int a = luma_copy_props(original, "/chosen/plat", plat);
	int b = luma_copy_props(original, "/chosen/config", config);

	return a < 0 ? a : b < 0 ? b : a + b;
}

static bool __init node_available(const void *fdt, int node)
{
	int len;
	const char *status = fdt_getprop(fdt, node, "status", &len);

	return !status || (len == 5 && !memcmp(status, "okay", 5)) ||
		(len == 3 && !memcmp(status, "ok", 3));
}

/* Native OF must remain responsible for its own memory-region bindings.
 * If a native reservation contains @pos, return true and set *next to its end
 * (at most @end). Otherwise return false and set *next to the start of the
 * first native reservation inside (@pos, @end), or to @end.
 */
static bool __init native_span(phys_addr_t pos, phys_addr_t end,
			       phys_addr_t *next)
{
	const void *fdt = initial_boot_params;
	int parent = fdt_path_offset(fdt, "/reserved-memory");
	int ac, sc, node;

	*next = end;
	if (parent < 0)
		return false;
	ac = fdt_address_cells(fdt, parent);
	sc = fdt_size_cells(fdt, parent);
	if (ac < 1 || ac > 2 || sc < 1 || sc > 2)
		panic("Luma FDT: unsupported native reservation cells");

	fdt_for_each_subnode(node, fdt, parent) {
		int len, i, cells = ac + sc;
		const __be32 *reg;

		if (!node_available(fdt, node))
			continue;
		reg = fdt_getprop(fdt, node, "reg", &len);
		if (!reg)
			continue;
		if (len % (cells * sizeof(*reg)))
			panic("Luma FDT: malformed native reservation");
		for (i = 0; i < len / sizeof(*reg); i += cells) {
			phys_addr_t start = of_read_number(reg + i, ac);
			phys_addr_t bytes = of_read_number(reg + i + ac, sc);

			if (!bytes)
				continue;
			if (start + bytes < start)
				panic("Luma FDT: native reservation overflow");
			if (start <= pos && pos < start + bytes) {
				*next = min(start + bytes, end);
				return true;
			}
			if (start > pos && start < *next)
				*next = start;
		}
	}
	return false;
}

/*
 * Keep a firmware reservation. The parts a native reservation describes stay
 * with native OF (it owns their no-map/reusable flags); only the rest is
 * reserved here, so a firmware block that is larger than its native
 * counterpart is still fully protected.
 */
static bool __init protect_range(phys_addr_t base, phys_addr_t size, bool nomap)
{
	phys_addr_t kernel_start = __pa_symbol(_text);
	phys_addr_t kernel_end = __pa_symbol(_end);
	phys_addr_t end, pos, next;
	bool covered = false, added = false;

	if (!size)
		return false;
	if (base + size < base)
		panic("Luma FDT: firmware reservation overflow");
	/* Some vendor entries describe SRAM/MMIO. They are not allocator RAM. */
	if (!memblock_is_region_memory(base, size))
		return false;
	if (base < kernel_end && kernel_start < base + size)
		panic("Luma FDT: firmware reservation overlaps kernel");

	end = base + size;
	for (pos = base; pos < end; pos = next) {
		if (native_span(pos, end, &next)) {
			covered = true;
			continue;
		}
		if (nomap ? memblock_mark_nomap(pos, next - pos) :
			    memblock_reserve(pos, next - pos))
			panic("Luma FDT: cannot retain firmware reservation");
		added = true;
	}
	if (covered && added)
		pr_warn("Luma FDT: firmware reservation %pa+%pa is only partly native, retained the rest\n",
			&base, &size);
	return added;
}

/*
 * Import the RAM banks the bootloader describes.  The embedded DT need not
 * know the board's memory map (it differs by SKU, and the bootloader may load
 * the kernel and initramfs into any bank); the bootloader's /memory nodes are
 * authoritative.  memblock merges banks the embedded DT already lists.
 * Must run before the firmware reservations, which skip non-memory ranges.
 */
void __init luma_import_memory(const void *original)
{
	int root, ac, sc, node, banks = 0;
	phys_addr_t total = 0;

	if (fdt_check_header(original))
		panic("Luma FDT: malformed original header");
	root = fdt_path_offset(original, "/");
	ac = fdt_address_cells(original, root);
	sc = fdt_size_cells(original, root);
	if (ac < 1 || ac > 2 || sc < 1 || sc > 2)
		panic("Luma FDT: unsupported root cells");

	fdt_for_each_subnode(node, original, root) {
		const char *type = fdt_getprop(original, node, "device_type", NULL);
		int len, i, cells = ac + sc;
		const __be32 *reg;

		if (!type || strcmp(type, "memory") || !node_available(original, node))
			continue;
		reg = fdt_getprop(original, node, "reg", &len);
		if (!reg || len % (cells * sizeof(*reg)))
			continue;
		for (i = 0; i < len / sizeof(*reg); i += cells) {
			phys_addr_t base = of_read_number(reg + i, ac);
			phys_addr_t size = of_read_number(reg + i + ac, sc);

			if (!size || base + size < base)
				continue;
			if (memblock_add(base, size))
				panic("Luma FDT: cannot add bootloader memory bank");
			pr_info("Luma: bootloader memory %pa+%pa\n", &base, &size);
			banks++;
			total += size;
		}
	}
	pr_info("Luma: imported %d bootloader memory banks, %llu MiB\n",
		banks, (unsigned long long)(total >> 20));
}

void __init luma_reserve_firmware(const void *original)
{
	int parent, ac, sc, node, i, retained = 0;
	uint64_t base, size;

	/* Use the libfdt routines linked by Linux, and reject malformed or
	 * non-progressing structure walks before reading reservation nodes.
	 */
	if (fdt_check_header(original))
		panic("Luma FDT: malformed original header");
	node = -1;
	for (;;) {
		int next = fdt_next_node(original, node, NULL);

		if (next == -FDT_ERR_NOTFOUND)
			break;
		if (next < 0 || next <= node)
			panic("Luma FDT: malformed original structure");
		node = next;
	}
	for (i = 0; i < fdt_num_mem_rsv(original); i++) {
		if (fdt_get_mem_rsv(original, i, &base, &size))
			panic("Luma FDT: malformed reserve map");
		retained += protect_range(base, size, false);
	}
	parent = fdt_path_offset(original, "/reserved-memory");
	if (parent < 0)
		return;
	ac = fdt_address_cells(original, parent);
	sc = fdt_size_cells(original, parent);
	if (ac < 1 || ac > 2 || sc < 1 || sc > 2)
		panic("Luma FDT: unsupported firmware reservation cells");
	fdt_for_each_subnode(node, original, parent) {
		int len, cells = ac + sc;
		const __be32 *reg;
		bool nomap;

		if (!node_available(original, node))
			continue;
		reg = fdt_getprop(original, node, "reg", &len);
		if (!reg)
			continue;
		if (len % (cells * sizeof(*reg)))
			panic("Luma FDT: malformed firmware reservation");
		nomap = fdt_getprop(original, node, "no-map", NULL) != NULL;
		for (i = 0; i < len / sizeof(*reg); i += cells) {
			base = of_read_number(reg + i, ac);
			size = of_read_number(reg + i + ac, sc);
			retained += protect_range(base, size, nomap);
		}
	}
	pr_info("Luma: retained %d additional bootloader RAM reservations\n",
		retained);
}
