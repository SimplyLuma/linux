// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/io.h>
#include <linux/string.h>

static unsigned long long base = 0;
static unsigned int size = 0x1000;
static char *wr = "";
module_param(base, ullong, 0444);
module_param(size, uint, 0444);
module_param(wr, charp, 0444);

static int hval(const char *s, unsigned long *out)
{
	unsigned long v = 0;
	int n = 0;
	while (s[n] && s[n] != 44 && s[n] != 61) {
		char c = s[n++];
		int d;
		if (c >= 48 && c <= 57) d = c - 48;
		else if (c >= 97 && c <= 102) d = c - 97 + 10;
		else if (c >= 65 && c <= 70) d = c - 65 + 10;
		else return -1;
		v = v * 16 + d;
	}
	*out = v;
	return n;
}

static int __init regdump_init(void)
{
	void __iomem *r;
	u32 v; int i; int zstart = -1;
	const char *p = wr;

	if (!base)
		return -EINVAL;
	r = ioremap(base, size);
	if (!r) {
		pr_err("regdump: ioremap failed\n");
		return -ENOMEM;
	}
	while (*p) {
		unsigned long off, val;
		int n = hval(p, &off);
		if (n <= 0 || p[n] != 61) break;
		p += n + 1;
		n = hval(p, &val);
		if (n <= 0) break;
		p += n;
		if (*p == 44) p++;
		writel((u32)val, r + off);
		pr_info("regdump: W %04lx = %08lx\n", off, val);
	}
	wmb();
	pr_info("regdump: %llx %x\n", base, size);
	for (i = 0; i + 4 <= (int)size; i += 4) {
		v = readl(r + i);
		if (v == 0) {
			if (zstart < 0) zstart = i;
			continue;
		}
		if (zstart >= 0) {
			pr_info("regdump: %04x-%04x zero\n", zstart, i - 4);
			zstart = -1;
		}
		pr_info("regdump: %04x = %08x\n", i, v);
	}
	if (zstart >= 0)
		pr_info("regdump: %04x-%04x zero\n", zstart, size - 4);
	iounmap(r);
	return 0;
}
static void __exit regdump_exit(void) { }
module_init(regdump_init);
module_exit(regdump_exit);
MODULE_LICENSE("GPL");
