// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/clk.h>
#include <linux/of.h>
#include <linux/of_clk.h>

static struct clk *held[16];
static int nheld;

static int __init clkfix_init(void)
{
	struct device_node *np;
	struct clk *c;
	int i, n;

	np = of_find_node_by_path("/soc@0/camss@acb3000");
	if (!np)
		np = of_find_node_by_path("/soc@0/camss@0xacb3000");
	if (!np)
		np = of_find_node_by_name(NULL, "camss");
	if (!np) {
		pr_info("clkfix: camss node not found\n");
		return 0;
	}
	pr_info("clkfix: node %pOF\n", np);
	n = of_property_count_strings(np, "clock-names");
	pr_info("clkfix: clock-names count %d\n", n);
	if (n < 0)
		n = 0;
	for (i = 0; i < n && nheld < 16; i++) {
		const char *nm = NULL;
		c = of_clk_get(np, i);
		if (IS_ERR(c)) {
			pr_info("clkfix: idx %d err %ld\n", i, PTR_ERR(c));
			continue;
		}
		if (of_property_read_string_index(np, "clock-names", i, &nm) < 0)
			nm = "?";
		pr_info("clkfix: %s rate=%lu -> enable\n", nm, clk_get_rate(c));
		clk_prepare_enable(c);
		pr_info("clkfix: %s now rate=%lu\n", nm, clk_get_rate(c));
		held[nheld++] = c;
	}
	for (i = n; i < n + 8 && nheld < 16; i++) {
		c = of_clk_get(np, i);
		if (IS_ERR(c))
			break;
		pr_info("clkfix: extra idx %d rate=%lu -> enable\n", i, clk_get_rate(c));
		clk_prepare_enable(c);
		held[nheld++] = c;
	}
	of_node_put(np);
	return 0;
}

static void __exit clkfix_exit(void)
{
	while (nheld > 0) {
		nheld--;
		clk_disable_unprepare(held[nheld]);
		clk_put(held[nheld]);
	}
}
module_init(clkfix_init);
module_exit(clkfix_exit);
MODULE_LICENSE("GPL");
