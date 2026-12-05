// SPDX-License-Identifier: GPL-2.0-only
/*
 * Samsung/Google Exynos Stage-2 Memory Protection Unit (S2MPU), v9.
 *
 * The S2MPU is a bus-master firewall in front of a device's DMA path (GPU,
 * codecs, camera, ...). Out of reset it blocks all traffic until its Memory
 * Protection Table (MPT) is programmed. On production Android this is done by
 * the pKVM hypervisor at EL2; here we program the same registers from EL1.
 *
 * The v9 programming order matters: a context id must be allocated to a VID
 * (CONTEXT_CFG_VALID_VID) before any L1ENTRY* register for that VID may be
 * written - otherwise the write is rejected on the bus and raises an SError.
 * The unit is then enabled per-VID via CTRL_PROT_EN_PER_VID_SET (CTRL0 stays
 * 0 on v9).
 *
 * For bring-up this installs a fully-permissive MPT: every 1GB granule is
 * marked read/write for every context-backed VID. Covering the whole map at
 * the 1GB L1 granule means the S2MPU never walks an L2 table, so no
 * walk-attribute/SLC tuning is needed. A future extension can install a
 * tighter, per-buffer allow list.
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/pm_runtime.h>
#include <linux/sizes.h>

#define S2MPU_CTRL0				0x0
#define S2MPU_V9_CFG_MPTW_ATTRIBUTE		0x10
#define S2MPU_INTERRUPT_ENABLE_PER_VID_SET	0x20
#define S2MPU_V9_CTRL_PROT_EN_PER_VID_SET	0x50
#define S2MPU_V9_CTRL_PROT_EN_PER_VID_CLR	0x54
#define S2MPU_INTERRUPT_CLEAR			0x2c
#define S2MPU_STATUS				0x68
#define S2MPU_STATUS_BUSY			GENMASK(1, 0)
#define S2MPU_VERSION				0x60
#define S2MPU_V9_CTRL_ERR_RESP_T_PER_VID_SET	0x70
#define S2MPU_NUM_CONTEXT			0x100
#define S2MPU_NUM_CONTEXT_MASK			GENMASK(3, 0)
#define S2MPU_CONTEXT_CFG_VALID_VID		0x104
#define S2MPU_ALL_INVALIDATION			0x1000
#define S2MPU_V9_SYNC_CMD			0x102c
#define S2MPU_V9_SYNC_COMP			0x1030
#define S2MPU_SYNC_DONE				BIT(0)
#define S2MPU_ALL_INVALIDATION_GO		BIT(0)
#define S2MPU_FAULT_STATUS			0x2000
#define S2MPU_FAULT_PA_LO(vid)			(0x2004 + (vid) * 0x20)
#define S2MPU_FAULT_PA_HI(vid)			(0x2008 + (vid) * 0x20)
#define S2MPU_FAULT_INFO(vid)			(0x2010 + (vid) * 0x20)
#define S2MPU_FAULT_AXI_ID(vid)			(0x2014 + (vid) * 0x20)
#define S2MPU_FAULT_STREAM(vid)			(0x2018 + (vid) * 0x20)
#define S2MPU_FAULT_WRITE			BIT(20)
#define S2MPU_L1ENTRY_L2_ADDR(vid, gb)		(0x4000 + ((vid) * 0x200) + ((gb) * 0x8))
#define S2MPU_L1ENTRY_ATTR(vid, gb)		(0x4004 + ((vid) * 0x200) + ((gb) * 0x8))

#define S2MPU_NR_VIDS				8
#define S2MPU_NR_GB_GRANULES			64
#define S2MPU_ALL_VIDS_BITMAP			GENMASK(S2MPU_NR_VIDS - 1, 0)

/* L1 attribute: 1GB granule (L2TABLE disabled), MPT_PROT in bits [2:1]. */
#define S2MPU_MPT_PROT_RW			3
#define S2MPU_L1ENTRY_ATTR_1G_RW		FIELD_PREP(GENMASK(2, 1), S2MPU_MPT_PROT_RW)

/* CONTEXT_CFG_VALID_VID: 4 bits per context - [vid in low 3, valid in bit 3]. */
#define S2MPU_CTX_CFG_VALID(ctx)		BIT((4 * (ctx)) + 3)
#define S2MPU_CTX_CFG_VID(ctx, vid)		(((u32)(vid) & 0x7) << (4 * (ctx)))

/* v9 SMPT: one nibble per 4 KiB, with write/read in bits 3/2. */
#define S2MPU_L2_GRANULE			SZ_4K
#define S2MPU_L2_SIZE				(SZ_1G / S2MPU_L2_GRANULE / 2)
#define S2MPU_L2_READ				BIT(2)
#define S2MPU_L2_WRITE				BIT(3)
#define S2MPU_L1_L2_4K				BIT(0)
#define S2MPU_L2_ADDR_SHIFT			4
#define S2MPU_RO_GB_FIRST			4
#define S2MPU_RO_GB_LAST				33

struct exynos_s2mpu_region {
	phys_addr_t start;
	phys_addr_t end;
};

struct exynos_s2mpu_table {
	u8 *entries;
	dma_addr_t dma;
};

struct exynos_s2mpu {
	void __iomem *base;
	struct notifier_block genpd_nb;
	unsigned int num_ctx;
	struct exynos_s2mpu_table *tables;
	struct exynos_s2mpu_region regions[2];
	spinlock_t lock;
};

static int exynos_s2mpu_add_region(struct device *dev,
				  struct exynos_s2mpu *s2mpu,
				  struct exynos_s2mpu_region *region,
				  const char *name, u8 perm)
{
	struct device_node *np;
	struct reserved_mem *mem;
	phys_addr_t addr;
	int index;

	index = of_property_match_string(dev->of_node, "memory-region-names", name);
	if (index < 0)
		return index;

	np = of_parse_phandle(dev->of_node, "memory-region", index);
	if (!np)
		return -EINVAL;
	/*
	 * The firewall also protects modem-off boots. The reserved-memory
	 * nodes must be active even while the modem consumer is disabled.
	 */
	mem = of_property_read_bool(np, "no-map") ? of_reserved_mem_lookup(np) : NULL;
	of_node_put(np);
	if (!mem || !mem->size ||
	    mem->base >= (u64)S2MPU_NR_GB_GRANULES * SZ_1G ||
	    mem->size > (u64)S2MPU_NR_GB_GRANULES * SZ_1G - mem->base ||
	    !IS_ALIGNED(mem->base, S2MPU_L2_GRANULE) ||
	    !IS_ALIGNED(mem->size, S2MPU_L2_GRANULE))
		return -EINVAL;

	region->start = mem->base;
	region->end = mem->base + mem->size - 1;
	for (addr = region->start; addr <= region->end; addr += S2MPU_L2_GRANULE) {
		unsigned int gb = addr / SZ_1G;
		unsigned int page = (addr % SZ_1G) / S2MPU_L2_GRANULE;
		struct exynos_s2mpu_table *table = &s2mpu->tables[gb];

		if (gb >= S2MPU_RO_GB_FIRST && gb <= S2MPU_RO_GB_LAST)
			return -EINVAL;

		if (!table->entries) {
			table->entries = dmam_alloc_coherent(dev, S2MPU_L2_SIZE,
							    &table->dma, GFP_KERNEL);
			if (!table->entries)
				return -ENOMEM;
			if (!IS_ALIGNED(table->dma, S2MPU_L2_SIZE))
				return -EINVAL;
		}

		if (table->entries[page / 2] & (0xf << (4 * (page % 2))))
			return -EINVAL;

		table->entries[page / 2] |= perm << (4 * (page % 2));
	}

	return 0;
}

static irqreturn_t exynos_s2mpu_fault(int irq, void *data)
{
	struct device *dev = data;
	struct exynos_s2mpu *s2mpu = dev_get_drvdata(dev);
	unsigned long flags, pending;
	unsigned int vid;

	spin_lock_irqsave(&s2mpu->lock, flags);
	pending = readl_relaxed(s2mpu->base + S2MPU_FAULT_STATUS) & S2MPU_ALL_VIDS_BITMAP;
	for_each_set_bit(vid, &pending, S2MPU_NR_VIDS) {
		u64 addr = (u64)readl_relaxed(s2mpu->base + S2MPU_FAULT_PA_HI(vid)) << 32;
		u32 info = readl_relaxed(s2mpu->base + S2MPU_FAULT_INFO(vid));
		u32 axi = readl_relaxed(s2mpu->base + S2MPU_FAULT_AXI_ID(vid));
		u32 stream = readl_relaxed(s2mpu->base + S2MPU_FAULT_STREAM(vid));

		addr |= readl_relaxed(s2mpu->base + S2MPU_FAULT_PA_LO(vid));
		dev_err_ratelimited(dev, "DMA fault VID %u addr %#llx %s (info %#x AXI %#x stream %#x)\n",
				    vid, addr, info & S2MPU_FAULT_WRITE ? "write" : "read",
				    info, axi, stream);
		writel_relaxed(BIT(vid), s2mpu->base + S2MPU_INTERRUPT_CLEAR);
	}
	spin_unlock_irqrestore(&s2mpu->lock, flags);

	return pending ? IRQ_HANDLED : IRQ_NONE;
}

static int exynos_s2mpu_install_policy(struct exynos_s2mpu *s2mpu)
{
	void __iomem *base = s2mpu->base;
	unsigned long flags;
	unsigned int vid, gb;
	u32 contexts = 0, status;
	int ret;

	for (vid = 0; vid < S2MPU_NR_VIDS; vid++)
		contexts |= S2MPU_CTX_CFG_VALID(vid) | S2MPU_CTX_CFG_VID(vid, vid);

	spin_lock_irqsave(&s2mpu->lock, flags);
	writel_relaxed(contexts, base + S2MPU_CONTEXT_CFG_VALID_VID);

	for (vid = 0; vid < S2MPU_NR_VIDS; vid++) {
		for (gb = 0; gb < S2MPU_NR_GB_GRANULES; gb++) {
			const struct exynos_s2mpu_table *table = &s2mpu->tables[gb];
			u32 attr = 0;

			if (gb >= S2MPU_RO_GB_FIRST && gb <= S2MPU_RO_GB_LAST)
				continue;
			if (table->entries) {
				writel(table->dma >> S2MPU_L2_ADDR_SHIFT,
				       base + S2MPU_L1ENTRY_L2_ADDR(vid, gb));
				attr = S2MPU_L1_L2_4K;
			}
			writel_relaxed(attr, base + S2MPU_L1ENTRY_ATTR(vid, gb));
		}
	}

	writel(S2MPU_ALL_INVALIDATION_GO, base + S2MPU_ALL_INVALIDATION);
	writel_relaxed(S2MPU_SYNC_DONE, base + S2MPU_V9_SYNC_CMD);
	ret = readl_poll_timeout_atomic(base + S2MPU_V9_SYNC_COMP, status,
					status & S2MPU_SYNC_DONE, 1, 1000);
	if (ret)
		goto out;
	ret = readl_poll_timeout_atomic(base + S2MPU_STATUS, status,
					!(status & S2MPU_STATUS_BUSY), 1, 1000);
	if (ret)
		goto out;

	writel_relaxed(0, base + S2MPU_V9_CFG_MPTW_ATTRIBUTE);
	writel_relaxed(S2MPU_ALL_VIDS_BITMAP, base + S2MPU_V9_CTRL_ERR_RESP_T_PER_VID_SET);
	writel_relaxed(0, base + S2MPU_CTRL0);
	writel_relaxed(S2MPU_ALL_VIDS_BITMAP, base + S2MPU_V9_CTRL_PROT_EN_PER_VID_SET);
	writel(S2MPU_ALL_VIDS_BITMAP, base + S2MPU_INTERRUPT_ENABLE_PER_VID_SET);
out:
	spin_unlock_irqrestore(&s2mpu->lock, flags);

	return ret;
}

static int exynos_s2mpu_prepare_policy(struct platform_device *pdev,
				     struct exynos_s2mpu *s2mpu)
{
	struct device *dev = &pdev->dev;
	int irq, ret;

	/*
	 * Tables must outlive the firewall. The fixed platform device uses
	 * the built-in driver and has no userspace unbind interface.
	 */
	if (IS_MODULE(CONFIG_EXYNOS_S2MPU))
		return -EOPNOTSUPP;

	/* A missing context cannot be qualified as blocked on this revision. */
	if (s2mpu->num_ctx != S2MPU_NR_VIDS)
		return dev_err_probe(dev, -EINVAL, "policy requires all eight VID contexts\n");

	if (!of_property_read_bool(dev->of_node, "built-in-sync") ||
	    of_count_phandle_with_args(dev->of_node, "memory-region", NULL) != 2 ||
	    of_property_count_strings(dev->of_node, "memory-region-names") != 2)
		return -EINVAL;

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(36));
	if (ret)
		return ret;

	s2mpu->tables = devm_kcalloc(dev, S2MPU_NR_GB_GRANULES,
				    sizeof(*s2mpu->tables), GFP_KERNEL);
	if (!s2mpu->tables)
		return -ENOMEM;

	ret = exynos_s2mpu_add_region(dev, s2mpu, &s2mpu->regions[0], "ipc",
				     S2MPU_L2_READ | S2MPU_L2_WRITE);
	if (ret)
		return dev_err_probe(dev, ret, "invalid IPC DMA region\n");
	/* The CP boot ROM reads the status page as well as writing MSIs. */
	ret = exynos_s2mpu_add_region(dev, s2mpu, &s2mpu->regions[1], "msi",
				     S2MPU_L2_READ | S2MPU_L2_WRITE);
	if (ret)
		return dev_err_probe(dev, ret, "invalid MSI DMA region\n");

	spin_lock_init(&s2mpu->lock);
	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;

	return devm_request_irq(dev, irq, exynos_s2mpu_fault, 0, dev_name(dev), dev);
}

static void exynos_s2mpu_install(struct exynos_s2mpu *s2mpu)
{
	void __iomem *base = s2mpu->base;
	u8 ctx_vid[S2MPU_NR_VIDS] = { };
	unsigned int num_ctx = s2mpu->num_ctx;
	unsigned int ctx, gb;
	unsigned int vid_bmap;
	u32 ctx_cfg = 0;

	/*
	 * Allocate a context id to each VID (in order), building the
	 * CONTEXT_CFG_VALID_VID value. This MUST be written before any L1ENTRY
	 * register for the corresponding VID, or the L1 write bus-errors.
	 */
	vid_bmap = S2MPU_ALL_VIDS_BITMAP;
	for (ctx = 0; ctx < num_ctx && vid_bmap; ctx++) {
		unsigned int vid = __ffs(vid_bmap);

		vid_bmap &= ~BIT(vid);
		ctx_vid[ctx] = vid;
		ctx_cfg |= S2MPU_CTX_CFG_VID(ctx, vid) | S2MPU_CTX_CFG_VALID(ctx);
	}
	writel_relaxed(ctx_cfg, base + S2MPU_CONTEXT_CFG_VALID_VID);

	/* Grant RW to the whole address map at the 1GB granule for each VID. */
	for (ctx = 0; ctx < num_ctx; ctx++)
		for (gb = 0; gb < S2MPU_NR_GB_GRANULES; gb++)
			writel_relaxed(S2MPU_L1ENTRY_ATTR_1G_RW,
				       base + S2MPU_L1ENTRY_ATTR(ctx_vid[ctx], gb));

	/*
	 * Make the unit fully transparent, mirroring the vendor pKVM EL1 resume
	 * path (which CLEARs per-VID enforcement and leaves CTRL0=0 before the
	 * hypervisor installs its own MPT). Leaving per-VID protection ENABLED,
	 * even with an all-permissive MPT, can make a v9 unit silently drop a
	 * transaction whose context is not the one it expects - without latching
	 * a fault - which looks exactly like our GPU_BUS_FAULT + FAULT_STATUS=0.
	 * Disabling enforcement outright avoids that class of failure.
	 */
	writel_relaxed(0, base + S2MPU_INTERRUPT_ENABLE_PER_VID_SET);
	writel_relaxed(S2MPU_ALL_VIDS_BITMAP,
		       base + S2MPU_V9_CTRL_PROT_EN_PER_VID_CLR);
	writel_relaxed(0, base + S2MPU_CTRL0);

	/* Flush the MPT cache and make all of the above visible. */
	writel_relaxed(S2MPU_ALL_INVALIDATION_GO, base + S2MPU_ALL_INVALIDATION);
	wmb();
}

/*
 * The MPT lives in the DPU power domain and is lost every time it gates. genpd
 * fires GENPD_NOTIFY_ON from genpd_power_on(), which genpd_runtime_resume()
 * calls before resuming any device in the domain -- so the firewall is open
 * again before the DPP, DECON or DMA controller can issue a transaction. genpd
 * does not order peer devices, so a runtime_resume callback on this device
 * would not be enough.
 */
static int exynos_s2mpu_genpd_notify(struct notifier_block *nb,
				     unsigned long action, void *data)
{
	struct exynos_s2mpu *s2mpu = container_of(nb, struct exynos_s2mpu,
						  genpd_nb);

	if (action == GENPD_NOTIFY_ON) {
		if (s2mpu->tables)
			return notifier_from_errno(exynos_s2mpu_install_policy(s2mpu));
		exynos_s2mpu_install(s2mpu);
	}

	return NOTIFY_OK;
}

static int exynos_s2mpu_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct exynos_s2mpu *s2mpu;
	u32 version;
	int ret;

	s2mpu = devm_kzalloc(dev, sizeof(*s2mpu), GFP_KERNEL);
	if (!s2mpu)
		return -ENOMEM;

	s2mpu->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(s2mpu->base))
		return PTR_ERR(s2mpu->base);

	version = readl_relaxed(s2mpu->base + S2MPU_VERSION);
	s2mpu->num_ctx = readl_relaxed(s2mpu->base + S2MPU_NUM_CONTEXT) &
			 S2MPU_NUM_CONTEXT_MASK;
	if (of_property_present(dev->of_node, "memory-region")) {
		if ((version & GENMASK(31, 16)) != 0x90000000)
			return -ENODEV;
		platform_set_drvdata(pdev, s2mpu);
		ret = exynos_s2mpu_prepare_policy(pdev, s2mpu);
		if (ret)
			return ret;
	} else if (!s2mpu->num_ctx) {
		dev_warn(dev, "no MPT contexts (version %#x); leaving as-is\n",
			 version);
		return 0;
	}

	platform_set_drvdata(pdev, s2mpu);
	if (!s2mpu->tables)
		exynos_s2mpu_install(s2mpu);

	/*
	 * An always-on unit has no domain to watch, and dev_pm_genpd_add_notifier()
	 * says -ENODEV for it.  That is not a failure: the permissive mapping is
	 * already installed above, there is no power-down to lose it to, and
	 * nothing needs re-installing until system sleep -- which resume_early
	 * below covers.  Treating it as fatal left the unit open but the device
	 * unbound, so anything naming it in access-controllers waited forever for
	 * a supplier that would never be ready.
	 */
	s2mpu->genpd_nb.notifier_call = exynos_s2mpu_genpd_notify;
	ret = dev_pm_genpd_add_notifier(dev, &s2mpu->genpd_nb);
	if (ret && ret != -ENODEV)
		return dev_err_probe(dev, ret, "cannot watch the power domain\n");

	if (s2mpu->tables) {
		int install_err = exynos_s2mpu_install_policy(s2mpu);

		/*
		 * Do not release tables already published to a hardware walker.
		 * A timeout leaves CH0 disabled in the board description.
		 */
		if (install_err)
			dev_err(dev, "DMA policy invalidation timed out; keep CH0 disabled\n");
		else
			dev_info(dev, "v9 DMA policy installed for all VIDs\n");
		if (!ret)
			pm_runtime_enable(dev);
		return 0;
	}

	if (ret == -ENODEV) {
		dev_info(dev, "v9 allow-all installed, always-on (version %#x, %u contexts)\n",
			 version, s2mpu->num_ctx);
		return 0;
	}

	/*
	 * Nothing here ever takes a reference: the unit has no clients of its
	 * own, and the masters it guards keep the domain up while they run.
	 * Enabling runtime PM is what lets the domain gate at all -- genpd
	 * counts a device with runtime PM disabled as not-suspended, so leaving
	 * it off vetoed every power-off for the whole domain.
	 */
	pm_runtime_enable(dev);

	dev_info(dev, "v9 allow-all installed (version %#x, %u contexts)\n",
		 version, s2mpu->num_ctx);

	return 0;
}

/*
 * Firmware resets these units to blocking across system sleep, and the genpd
 * notifier above cannot cover the always-on ones: their domain never gates, so
 * nothing fires.  Reinstall on resume_early, before any consumer's resume
 * callback can issue a transaction -- consumers that name us in
 * access-controllers are ordered after us, which is what that link is for here.
 */
static int __maybe_unused exynos_s2mpu_resume_early(struct device *dev)
{
	struct exynos_s2mpu *s2mpu = dev_get_drvdata(dev);

	if (!s2mpu)
		return 0;
	if (s2mpu->tables)
		return exynos_s2mpu_install_policy(s2mpu);

	exynos_s2mpu_install(s2mpu);
	return 0;
}

static const struct dev_pm_ops exynos_s2mpu_pm_ops = {
	.resume_early = exynos_s2mpu_resume_early,
};

static const struct of_device_id exynos_s2mpu_of_match[] = {
	{ .compatible = "google,s2mpu-v9" },
	{ }
};
MODULE_DEVICE_TABLE(of, exynos_s2mpu_of_match);

static struct platform_driver exynos_s2mpu_driver = {
	.probe	= exynos_s2mpu_probe,
	.driver	= {
		.name		= "exynos-s2mpu",
		.of_match_table	= exynos_s2mpu_of_match,
		.pm		= pm_sleep_ptr(&exynos_s2mpu_pm_ops),
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(exynos_s2mpu_driver);

MODULE_DESCRIPTION("Exynos/Google S2MPU v9 driver");
MODULE_LICENSE("GPL");
