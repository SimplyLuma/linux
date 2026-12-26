// SPDX-License-Identifier: GPL-2.0
/*
 * CS40L50 Advanced Haptic Driver with waveform memory,
 * integrated DSP, and closed-loop algorithms
 *
 * Copyright 2024 Cirrus Logic, Inc.
 *
 * Author: James Ogletree <james.ogletree@cirrus.com>
 */

#include <linux/delay.h>
#include <linux/firmware/cirrus/cs_dsp.h>
#include <linux/firmware/cirrus/wmfw.h>
#include <linux/mfd/core.h>
#include <linux/mfd/cs40l50.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/sysfs.h>

static const struct mfd_cell cs40l50_devs[] = {
	{ .name = "cs40l50-codec", },
	{ .name = "cs40l50-vibra", },
};

static const struct mfd_cell cs40l26_devs[] = {
	{ .name = "cs40l50-vibra", },
};

const struct regmap_config cs40l50_regmap = {
	.reg_bits =		32,
	.reg_stride =		4,
	.val_bits =		32,
	.reg_format_endian =	REGMAP_ENDIAN_BIG,
	.val_format_endian =	REGMAP_ENDIAN_BIG,
};
EXPORT_SYMBOL_GPL(cs40l50_regmap);

static const char * const cs40l50_supplies[] = {
	"vdd-io",
};

static const struct regmap_irq cs40l50_reg_irqs[] = {
	REGMAP_IRQ_REG(CS40L50_DSP_QUEUE_IRQ, CS40L50_IRQ1_INT_2_OFFSET,
		       CS40L50_DSP_QUEUE_MASK),
	REGMAP_IRQ_REG(CS40L50_AMP_SHORT_IRQ, CS40L50_IRQ1_INT_1_OFFSET,
		       CS40L50_AMP_SHORT_MASK),
	REGMAP_IRQ_REG(CS40L50_TEMP_ERR_IRQ, CS40L50_IRQ1_INT_8_OFFSET,
		       CS40L50_TEMP_ERR_MASK),
	REGMAP_IRQ_REG(CS40L50_BST_UVP_IRQ, CS40L50_IRQ1_INT_9_OFFSET,
		       CS40L50_BST_UVP_MASK),
	REGMAP_IRQ_REG(CS40L50_BST_SHORT_IRQ, CS40L50_IRQ1_INT_9_OFFSET,
		       CS40L50_BST_SHORT_MASK),
	REGMAP_IRQ_REG(CS40L50_BST_ILIMIT_IRQ, CS40L50_IRQ1_INT_9_OFFSET,
		       CS40L50_BST_ILIMIT_MASK),
	REGMAP_IRQ_REG(CS40L50_UVLO_VDDBATT_IRQ, CS40L50_IRQ1_INT_10_OFFSET,
		       CS40L50_UVLO_VDDBATT_MASK),
	REGMAP_IRQ_REG(CS40L50_GLOBAL_ERROR_IRQ, CS40L50_IRQ1_INT_18_OFFSET,
		       CS40L50_GLOBAL_ERROR_MASK),
};

static const struct regmap_irq_chip cs40l50_irq_chip = {
	.name =		"cs40l50",
	.status_base =	CS40L50_IRQ1_INT_1,
	.mask_base =	CS40L50_IRQ1_MASK_1,
	.ack_base =	CS40L50_IRQ1_INT_1,
	.num_regs =	22,
	.irqs =		cs40l50_reg_irqs,
	.num_irqs =	ARRAY_SIZE(cs40l50_reg_irqs),
	.runtime_pm =	true,
};

/* CS40L26 reports everything the driver handles in IRQ1_EINT_1 */
static const struct regmap_irq cs40l26_reg_irqs[] = {
	REGMAP_IRQ_REG(CS40L50_DSP_QUEUE_IRQ, 0, CS40L26_DSP_QUEUE_MASK),
	REGMAP_IRQ_REG(CS40L50_AMP_SHORT_IRQ, 0, CS40L26_AMP_ERR_MASK),
	REGMAP_IRQ_REG(CS40L50_TEMP_ERR_IRQ, 0, CS40L26_TEMP_ERR_MASK),
	REGMAP_IRQ_REG(CS40L50_BST_UVP_IRQ, 0, CS40L26_BST_UVP_MASK),
	REGMAP_IRQ_REG(CS40L50_BST_SHORT_IRQ, 0, CS40L26_BST_SHORT_MASK),
	REGMAP_IRQ_REG(CS40L26_BST_OVP_IRQ, 0, CS40L26_BST_OVP_MASK),
};

static const struct regmap_irq_chip cs40l26_irq_chip = {
	.name =		"cs40l26",
	.status_base =	CS40L26_IRQ1_EINT_1,
	.mask_base =	CS40L26_IRQ1_MASK_1,
	.ack_base =	CS40L26_IRQ1_EINT_1,
	.num_regs =	1,
	.irqs =		cs40l26_reg_irqs,
	.num_irqs =	ARRAY_SIZE(cs40l26_reg_irqs),
	.runtime_pm =	true,
};

int cs40l50_dsp_write(struct device *dev, struct regmap *regmap, u32 val)
{
	struct cs40l50 *cs40l50 = dev_get_drvdata(dev);
	u32 reg = cs40l50->variant->mbox_reg;
	int i, ret;
	u32 ack;

	/* Device NAKs if hibernating, so optionally retry */
	for (i = 0; i < CS40L50_DSP_TIMEOUT_COUNT; i++) {
		ret = regmap_write(regmap, reg, val);
		if (!ret)
			break;

		usleep_range(CS40L50_DSP_POLL_US, CS40L50_DSP_POLL_US + 100);
	}

	/* If the write never took place, no need to check for the ACK */
	if (i == CS40L50_DSP_TIMEOUT_COUNT) {
		dev_err(dev, "Timed out writing %#X to DSP: %d\n", val, ret);
		return ret;
	}

	ret = regmap_read_poll_timeout(regmap, reg, ack, !ack,
				       CS40L50_DSP_POLL_US,
				       CS40L50_DSP_POLL_US * CS40L50_DSP_TIMEOUT_COUNT);
	if (ret)
		dev_err(dev, "DSP failed to ACK %#X: %d\n", val, ret);

	return ret;
}
EXPORT_SYMBOL_GPL(cs40l50_dsp_write);

/* Register address of an unpacked XM firmware control; call with pwr_lock held */
int cs40l50_ctl_reg(struct cs40l50 *cs40l50, const char *name, unsigned int alg, u32 *reg)
{
	struct cs_dsp_coeff_ctl *ctl;

	ctl = cs_dsp_get_ctl(&cs40l50->dsp, name, WMFW_ADSP2_XM, alg);
	if (!ctl) {
		dev_err(cs40l50->dev, "Firmware control %s (%#x) not found\n", name, alg);
		return -ENOENT;
	}

	*reg = CS40L50_XMEM_UNPACKED24_0 + (ctl->alg_region.base + ctl->offset) * sizeof(u32);

	return 0;
}
EXPORT_SYMBOL_GPL(cs40l50_ctl_reg);

static const struct cs_dsp_region cs40l50_dsp_regions[] = {
	{ .type = WMFW_HALO_PM_PACKED, .base = CS40L50_PMEM_0 },
	{ .type = WMFW_HALO_XM_PACKED, .base = CS40L50_XMEM_PACKED_0 },
	{ .type = WMFW_HALO_YM_PACKED, .base = CS40L50_YMEM_PACKED_0 },
	{ .type = WMFW_ADSP2_XM, .base = CS40L50_XMEM_UNPACKED24_0 },
	{ .type = WMFW_ADSP2_YM, .base = CS40L50_YMEM_UNPACKED24_0 },
};

static const struct reg_sequence cs40l50_internal_vamp_config[] = {
	{ CS40L50_BST_LPMODE_SEL, CS40L50_DCM_LOW_POWER },
	{ CS40L50_BLOCK_ENABLES2, CS40L50_OVERTEMP_WARN },
};

static const struct reg_sequence cs40l50_irq_mask_override[] = {
	{ CS40L50_IRQ1_MASK_2, CS40L50_IRQ_MASK_2_OVERRIDE },
	{ CS40L50_IRQ1_MASK_20, CS40L50_IRQ_MASK_20_OVERRIDE },
};

static int cs40l50_wseq_init(struct cs40l50 *cs40l50)
{
	const struct cs40l50_variant *variant = cs40l50->variant;
	struct cs_dsp *dsp = &cs40l50->dsp;

	cs40l50->wseqs[CS40L50_STANDBY].ctl = cs_dsp_get_ctl(dsp, "STANDBY_SEQUENCE",
							     WMFW_ADSP2_XM,
							     variant->pm_algo);
	if (!cs40l50->wseqs[CS40L50_STANDBY].ctl) {
		dev_err(cs40l50->dev, "Control not found for standby sequence\n");
		return -ENOENT;
	}

	cs40l50->wseqs[CS40L50_ACTIVE].ctl = cs_dsp_get_ctl(dsp, "ACTIVE_SEQUENCE",
							    WMFW_ADSP2_XM,
							    variant->pm_algo);
	if (!cs40l50->wseqs[CS40L50_ACTIVE].ctl) {
		dev_err(cs40l50->dev, "Control not found for active sequence\n");
		return -ENOENT;
	}

	cs40l50->wseqs[CS40L50_PWR_ON].ctl = cs_dsp_get_ctl(dsp, variant->pwr_on_seq,
							    WMFW_ADSP2_XM,
							    variant->pm_algo);
	if (!cs40l50->wseqs[CS40L50_PWR_ON].ctl) {
		dev_err(cs40l50->dev, "Control not found for power-on sequence\n");
		return -ENOENT;
	}

	return cs_dsp_wseq_init(&cs40l50->dsp, cs40l50->wseqs, ARRAY_SIZE(cs40l50->wseqs));
}

static int cs40l50_dsp_config(struct cs40l50 *cs40l50)
{
	int ret;

	/* Configure internal V_AMP supply */
	ret = regmap_multi_reg_write(cs40l50->regmap, cs40l50_internal_vamp_config,
				     ARRAY_SIZE(cs40l50_internal_vamp_config));
	if (ret)
		return ret;

	ret = cs_dsp_wseq_multi_write(&cs40l50->dsp, &cs40l50->wseqs[CS40L50_PWR_ON],
				      cs40l50_internal_vamp_config, CS_DSP_WSEQ_FULL,
				      ARRAY_SIZE(cs40l50_internal_vamp_config), false);
	if (ret)
		return ret;

	/* Override firmware defaults for IRQ masks */
	ret = regmap_multi_reg_write(cs40l50->regmap, cs40l50_irq_mask_override,
				     ARRAY_SIZE(cs40l50_irq_mask_override));
	if (ret)
		return ret;

	return cs_dsp_wseq_multi_write(&cs40l50->dsp, &cs40l50->wseqs[CS40L50_PWR_ON],
				       cs40l50_irq_mask_override, CS_DSP_WSEQ_FULL,
				       ARRAY_SIZE(cs40l50_irq_mask_override), false);
}

static int cs40l50_post_run(struct cs40l50 *cs40l50)
{
	int ret;

	ret = cs40l50_wseq_init(cs40l50);
	if (ret)
		return ret;

	ret = cs40l50_dsp_config(cs40l50);
	if (ret)
		dev_err(cs40l50->dev, "Failed to configure DSP: %d\n", ret);

	return ret;
}

static int cs40l50_dsp_post_run(struct cs_dsp *dsp)
{
	struct cs40l50 *cs40l50 = container_of(dsp, struct cs40l50, dsp);
	const struct cs40l50_variant *variant = cs40l50->variant;
	int ret;

	ret = variant->post_run(cs40l50);
	if (ret)
		return ret;

	ret = devm_mfd_add_devices(cs40l50->dev, PLATFORM_DEVID_NONE, variant->cells,
				   variant->num_cells, NULL, 0, NULL);
	if (ret)
		dev_err(cs40l50->dev, "Failed to add child devices: %d\n", ret);

	return ret;
}

static const struct cs_dsp_client_ops client_ops = {
	.post_run = cs40l50_dsp_post_run,
};

static void cs40l50_dsp_remove(void *data)
{
	cs_dsp_remove(data);
}

static int cs40l50_dsp_init(struct cs40l50 *cs40l50)
{
	int ret;

	cs40l50->dsp.num = 1;
	cs40l50->dsp.type = WMFW_HALO;
	cs40l50->dsp.dev = cs40l50->dev;
	cs40l50->dsp.regmap = cs40l50->regmap;
	cs40l50->dsp.base = CS40L50_CORE_BASE;
	cs40l50->dsp.base_sysinfo = CS40L50_SYS_INFO_ID;
	cs40l50->dsp.mem = cs40l50_dsp_regions;
	cs40l50->dsp.num_mems = ARRAY_SIZE(cs40l50_dsp_regions);
	cs40l50->dsp.no_core_startstop = true;
	cs40l50->dsp.client_ops = &client_ops;

	ret = cs_dsp_halo_init(&cs40l50->dsp);
	if (ret)
		return ret;

	return devm_add_action_or_reset(cs40l50->dev, cs40l50_dsp_remove,
					&cs40l50->dsp);
}

static int cs40l50_load(struct cs40l50 *cs40l50)
{
	int ret;

	ret = cs40l50_dsp_write(cs40l50->dev, cs40l50->regmap, CS40L50_SHUTDOWN);
	if (ret)
		return ret;

	ret = cs_dsp_power_up(&cs40l50->dsp, cs40l50->fw, CS40L50_FW,
			      cs40l50->bin, CS40L50_WT, "cs40l50");
	if (ret)
		return ret;

	ret = cs40l50_dsp_write(cs40l50->dev, cs40l50->regmap, CS40L50_SYSTEM_RESET);
	if (ret)
		return ret;

	return cs40l50_dsp_write(cs40l50->dev, cs40l50->regmap, CS40L50_PREVENT_HIBER);
}

static int cs40l50_reset_dsp(struct cs40l50 *cs40l50)
{
	int ret;

	mutex_lock(&cs40l50->lock);

	if (cs40l50->dsp.running)
		cs_dsp_stop(&cs40l50->dsp);

	if (cs40l50->dsp.booted)
		cs_dsp_power_down(&cs40l50->dsp);

	ret = cs40l50->variant->load(cs40l50);
	if (ret)
		goto err_mutex;

	ret = cs_dsp_run(&cs40l50->dsp);
err_mutex:
	mutex_unlock(&cs40l50->lock);

	return ret;
}

static void cs40l50_dsp_power_down(void *data)
{
	cs_dsp_power_down(data);
}

static void cs40l50_dsp_stop(void *data)
{
	cs_dsp_stop(data);
}

static void cs40l50_dsp_bringup(const struct firmware *bin, void *context)
{
	struct cs40l50 *cs40l50 = context;
	u32 nwaves;
	int ret;

	/* Wavetable is optional; bringup DSP regardless */
	cs40l50->bin = bin;

	/* Keep the device out of hibernation until the firmware runs */
	ret = pm_runtime_resume_and_get(cs40l50->dev);
	if (ret)
		goto err_fw;

	ret = cs40l50_reset_dsp(cs40l50);
	if (ret) {
		dev_err(cs40l50->dev, "Failed to reset DSP: %d\n", ret);
		goto err_pm;
	}

	ret = regmap_read(cs40l50->regmap, cs40l50->num_waves_reg, &nwaves);
	if (ret)
		goto err_pm;

	dev_info(cs40l50->dev, "%u RAM effects loaded\n", nwaves);

	/* Add teardown actions for first-time bringup */
	ret = devm_add_action_or_reset(cs40l50->dev, cs40l50_dsp_power_down,
				       &cs40l50->dsp);
	if (ret) {
		dev_err(cs40l50->dev, "Failed to add power down action: %d\n", ret);
		goto err_pm;
	}

	ret = devm_add_action_or_reset(cs40l50->dev, cs40l50_dsp_stop, &cs40l50->dsp);
	if (ret)
		dev_err(cs40l50->dev, "Failed to add stop action: %d\n", ret);
err_pm:
	pm_runtime_put_autosuspend(cs40l50->dev);
err_fw:
	release_firmware(cs40l50->bin);
	release_firmware(cs40l50->fw);
}

static void cs40l50_request_firmware(const struct firmware *fw, void *context)
{
	struct cs40l50 *cs40l50 = context;
	int ret;

	if (!fw) {
		dev_err(cs40l50->dev, "No firmware file found\n");
		return;
	}

	cs40l50->fw = fw;

	ret = request_firmware_nowait(THIS_MODULE, FW_ACTION_UEVENT, cs40l50->variant->wt_name,
				      cs40l50->dev, GFP_KERNEL, cs40l50,
				      cs40l50_dsp_bringup);
	if (ret) {
		dev_err(cs40l50->dev, "Failed to request %s: %d\n",
			cs40l50->variant->wt_name, ret);
		release_firmware(cs40l50->fw);
	}
}

struct cs40l50_irq {
	const char *name;
	int irq;
	int rls;
	int virq;
};

static struct cs40l50_irq cs40l50_irqs[] = {
	{ "DSP", CS40L50_DSP_QUEUE_IRQ, },
	{ "Global", CS40L50_GLOBAL_ERROR_IRQ, },
	{ "Boost UVLO", CS40L50_UVLO_VDDBATT_IRQ, },
	{ "Boost current limit", CS40L50_BST_ILIMIT_IRQ, },
	{ "Boost short", CS40L50_BST_SHORT_IRQ, },
	{ "Boost undervolt", CS40L50_BST_UVP_IRQ, },
	{ "Overtemp", CS40L50_TEMP_ERR_IRQ, },
	{ "Amp short", CS40L50_AMP_SHORT_IRQ, },
	{ }
};

static struct cs40l50_irq cs40l26_irqs[] = {
	{ "DSP", CS40L50_DSP_QUEUE_IRQ, },
	{ "Amp short", CS40L50_AMP_SHORT_IRQ, CS40L26_AMP_SHORT_RLS },
	{ "Overtemp", CS40L50_TEMP_ERR_IRQ, CS40L26_TEMP_RLS },
	{ "Boost undervolt", CS40L50_BST_UVP_IRQ, CS40L26_BST_UVP_RLS },
	{ "Boost short", CS40L50_BST_SHORT_IRQ, CS40L26_BST_SHORT_RLS },
	{ "Boost overvolt", CS40L26_BST_OVP_IRQ, CS40L26_BST_OVP_RLS },
	{ }
};

static struct cs40l50_irq *cs40l50_irq_list(struct cs40l50 *cs40l50)
{
	return cs40l50->variant->type == CS40L26 ? cs40l26_irqs : cs40l50_irqs;
}

static const struct reg_sequence cs40l50_err_rls[] = {
	{ CS40L50_ERR_RLS, CS40L50_GLOBAL_ERR_RLS_SET },
	{ CS40L50_ERR_RLS, CS40L50_GLOBAL_ERR_RLS_CLEAR },
};

/* CS40L26 releases each error with its own bit: clear, set, clear */
static int cs40l26_err_rls(struct cs40l50 *cs40l50, int bit)
{
	u32 val;
	int ret;

	ret = regmap_read(cs40l50->regmap, CS40L26_ERROR_RELEASE, &val);
	if (ret)
		return ret;

	val &= ~BIT(bit);
	ret = regmap_write(cs40l50->regmap, CS40L26_ERROR_RELEASE, val);
	if (ret)
		return ret;

	ret = regmap_write(cs40l50->regmap, CS40L26_ERROR_RELEASE, val | BIT(bit));
	if (ret)
		return ret;

	return regmap_write(cs40l50->regmap, CS40L26_ERROR_RELEASE, val);
}

static irqreturn_t cs40l50_hw_err(int irq, void *data)
{
	struct cs40l50 *cs40l50 = data;
	struct cs40l50_irq *irqs = cs40l50_irq_list(cs40l50);
	int ret = 0, i;

	mutex_lock(&cs40l50->lock);

	/* Log hardware interrupt and execute error release sequence */
	for (i = 1; irqs[i].name; i++) {
		if (irqs[i].virq == irq) {
			dev_err(cs40l50->dev, "%s error\n", irqs[i].name);
			if (cs40l50->variant->type == CS40L26)
				ret = cs40l26_err_rls(cs40l50, irqs[i].rls);
			else
				ret = regmap_multi_reg_write(cs40l50->regmap, cs40l50_err_rls,
							     ARRAY_SIZE(cs40l50_err_rls));
			break;
		}
	}

	mutex_unlock(&cs40l50->lock);
	return IRQ_RETVAL(!ret);
}

static irqreturn_t cs40l50_dsp_queue(int irq, void *data)
{
	struct cs40l50 *cs40l50 = data;
	u32 rd_ptr, val, wt_ptr;
	int ret = 0;

	mutex_lock(&cs40l50->lock);

	/* Read from DSP queue, log, and update read pointer */
	while (!ret && cs40l50->queue_wt) {
		ret = regmap_read(cs40l50->regmap, cs40l50->queue_wt, &wt_ptr);
		if (ret)
			break;

		ret = regmap_read(cs40l50->regmap, cs40l50->queue_rd, &rd_ptr);
		if (ret)
			break;

		/* Check if queue is empty */
		if (wt_ptr == rd_ptr)
			break;

		ret = regmap_read(cs40l50->regmap, rd_ptr, &val);
		if (ret)
			break;

		dev_dbg(cs40l50->dev, "DSP payload: %#X", val);

		rd_ptr += sizeof(u32);

		if (rd_ptr > cs40l50->queue_end)
			rd_ptr = cs40l50->queue_base;

		ret = regmap_write(cs40l50->regmap, cs40l50->queue_rd, rd_ptr);
	}

	mutex_unlock(&cs40l50->lock);

	return IRQ_RETVAL(!ret);
}

static int cs40l50_irq_init(struct cs40l50 *cs40l50)
{
	struct cs40l50_irq *irqs = cs40l50_irq_list(cs40l50);
	int ret, i, virq;

	ret = devm_regmap_add_irq_chip(cs40l50->dev, cs40l50->regmap, cs40l50->irq,
				       IRQF_ONESHOT | IRQF_SHARED, 0,
				       cs40l50->variant->irq_chip, &cs40l50->irq_data);
	if (ret) {
		dev_err(cs40l50->dev, "Failed adding IRQ chip\n");
		return ret;
	}

	for (i = 0; irqs[i].name; i++) {
		virq = regmap_irq_get_virq(cs40l50->irq_data, irqs[i].irq);
		if (virq < 0) {
			dev_err(cs40l50->dev, "Failed getting virq for %s\n",
				irqs[i].name);
			return virq;
		}

		irqs[i].virq = virq;

		/* Handle DSP and hardware interrupts separately */
		ret = devm_request_threaded_irq(cs40l50->dev, virq, NULL,
						i ? cs40l50_hw_err : cs40l50_dsp_queue,
						IRQF_ONESHOT | IRQF_SHARED,
						irqs[i].name, cs40l50);
		if (ret) {
			return dev_err_probe(cs40l50->dev, ret,
					     "Failed requesting %s IRQ\n",
					     irqs[i].name);
		}
	}

	return 0;
}

static int cs40l50_check_id(struct cs40l50 *cs40l50)
{
	int ret;

	ret = regmap_read(cs40l50->regmap, CS40L50_DEVID, &cs40l50->devid);
	if (ret)
		return ret;

	if (cs40l50->devid != CS40L50_DEVID_A)
		return -EINVAL;

	ret = regmap_read(cs40l50->regmap, CS40L50_REVID, &cs40l50->revid);
	if (ret)
		return ret;

	if (cs40l50->revid < CS40L50_REVID_B0)
		return -EINVAL;

	dev_dbg(cs40l50->dev, "Cirrus Logic CS40L50 rev. %02X\n", cs40l50->revid);

	return 0;
}

static int cs40l50_init(struct cs40l50 *cs40l50)
{
	cs40l50->queue_wt = CS40L50_DSP_QUEUE_WT;
	cs40l50->queue_rd = CS40L50_DSP_QUEUE_RD;
	cs40l50->queue_base = CS40L50_DSP_QUEUE_BASE;
	cs40l50->queue_end = CS40L50_DSP_QUEUE_END;
	cs40l50->num_waves_reg = CS40L50_NUM_WAVES;

	return 0;
}

static int cs40l26_check_id(struct cs40l50 *cs40l50)
{
	int ret;

	ret = regmap_read(cs40l50->regmap, CS40L50_DEVID, &cs40l50->devid);
	if (ret)
		return ret;

	ret = regmap_read(cs40l50->regmap, CS40L50_REVID, &cs40l50->revid);
	if (ret)
		return ret;

	cs40l50->devid &= CS40L26_DEVID_MASK;
	cs40l50->revid &= CS40L26_REVID_MASK;

	switch (cs40l50->devid) {
	case CS40L26_DEVID_L26A:
	case CS40L26_DEVID_L26B:
	case CS40L26_DEVID_L27A:
	case CS40L26_DEVID_L27B:
		break;
	default:
		dev_err(cs40l50->dev, "Unknown device ID %#08x\n", cs40l50->devid);
		return -EINVAL;
	}

	if (cs40l50->revid < CS40L26_REVID_A1)
		return -EINVAL;

	dev_info(cs40l50->dev, "Cirrus Logic CS40L26 ID %06X rev. %02X\n",
		 cs40l50->devid, cs40l50->revid);

	return 0;
}

static const struct attribute_group cs40l26_group;

static int cs40l26_init(struct cs40l50 *cs40l50)
{
	struct regmap *regmap = cs40l50->regmap;
	int ret;

	/*
	 * Effects triggered with the PLL in closed loop can lock up the DSP
	 * while the RAM firmware is being loaded, so open the loop first.
	 */
	ret = regmap_update_bits(regmap, CS40L26_REFCLK_INPUT, CS40L26_PLL_OPEN_LOOP,
				 CS40L26_PLL_OPEN_LOOP);
	if (ret)
		return ret;

	/* Keep the actuator output high impedance while the amplifier is off */
	ret = regmap_update_bits(regmap, CS40L26_TST_DAC_MSM_CONFIG, CS40L26_SPK_DEFAULT_HIZ,
				 CS40L26_SPK_DEFAULT_HIZ);
	if (ret)
		return ret;

	/* Only the interrupts this driver handles get unmasked */
	ret = regmap_write(regmap, CS40L26_IRQ1_MASK_1, 0xFFFFFFFF);
	if (ret)
		return ret;

	ret = regmap_write(regmap, CS40L26_IRQ1_MASK_2, 0xFFFFFFFF);
	if (ret)
		return ret;

	device_property_read_u32(cs40l50->dev, "cirrus,bst-ipk-microamp", &cs40l50->bst_ipk_ua);
	device_property_read_u32(cs40l50->dev, "cirrus,bst-ctl-microvolt", &cs40l50->bst_ctl_uv);
	device_property_read_u32(cs40l50->dev, "cirrus,vpbr-thld-uv", &cs40l50->vpbr_thld_uv);
	device_property_read_u32(cs40l50->dev, "cirrus,f0-default", &cs40l50->cal[CS40L26_CAL_F0]);
	device_property_read_u32(cs40l50->dev, "cirrus,redc-default",
				 &cs40l50->cal[CS40L26_CAL_REDC]);
	cs40l50->gain_limit = 100;

	ret = devm_device_add_group(cs40l50->dev, &cs40l26_group);
	if (ret)
		return ret;

	return 0;
}

static const char * const cs40l26_tuning[] = {
	"cs40l26-svc.bin",
	"cs40l26-dvl.bin",
};

static int cs40l26_load(struct cs40l50 *cs40l50)
{
	bool b2 = cs40l50->revid >= CS40L26_REVID_B2;
	u32 state_reg = b2 ? CS40L26_ROM_PM_CUR_STATE_B2 : CS40L26_ROM_PM_CUR_STATE;
	u32 halo_reg = b2 ? CS40L26_ROM_HALO_STATE_B2 : CS40L26_ROM_HALO_STATE;
	struct regmap *regmap = cs40l50->regmap;
	struct device *dev = cs40l50->dev;
	u32 state = 0, halo;
	int i, ret;

	ret = cs40l50_dsp_write(dev, regmap, CS40L50_PREVENT_HIBER);
	if (ret)
		return ret;

	ret = regmap_read(regmap, halo_reg, &halo);
	if (ret)
		return ret;

	if (halo != CS40L26_HALO_STATE_RUN)
		dev_warn(dev, "ROM firmware not running: %#x\n", halo);

	/* The ROM firmware must be idle before its core is stopped */
	for (i = 0; i < 40; i++) {
		ret = regmap_read(regmap, state_reg, &state);
		if (ret)
			return ret;

		if (state == CS40L26_STATE_SHUTDOWN || state == CS40L26_STATE_STANDBY)
			break;

		msleep(25);
	}

	if (i == 40)
		dev_warn(dev, "ROM firmware still busy (state %u)\n", state);

	ret = regmap_write(regmap, CS40L26_CCM_CORE_CONTROL, CS40L26_CCM_CORE_KILL);
	if (ret)
		return ret;

	ret = cs_dsp_power_up(&cs40l50->dsp, cs40l50->fw, CS40L26_FW,
			      cs40l50->bin, CS40L26_WT, "cs40l26");
	if (ret)
		return ret;

	/* Tuning of the speaker-style protection and of the excursion limiter */
	for (i = 0; i < ARRAY_SIZE(cs40l26_tuning); i++) {
		const struct firmware *fw;

		ret = firmware_request_nowarn(&fw, cs40l26_tuning[i], dev);
		if (ret) {
			dev_err(dev, "Motor protection file %s is missing\n", cs40l26_tuning[i]);
			goto err_power;
		}

		ret = cs_dsp_load_extra_coeff(&cs40l50->dsp, fw, cs40l26_tuning[i]);
		release_firmware(fw);
		if (ret)
			goto err_power;
	}

	return 0;

err_power:
	cs_dsp_power_down(&cs40l50->dsp);
	return ret;
}

static const struct reg_sequence cs40l26_a1_errata[] = {
	{ CS40L26_PLL_REFCLK_DETECT_0, 0x00000000 },
	{ CS40L26_TEST_KEY_CTRL, 0x00000055 },
	{ CS40L26_TEST_KEY_CTRL, 0x000000AA },
	{ CS40L26_TEST_LBST, 0x0100C080 },
	{ CS40L26_TEST_KEY_CTRL, 0x00000000 },
};

static int cs40l26_boost_config(struct cs40l50 *cs40l50)
{
	struct cs_dsp_wseq *pwr_on = &cs40l50->wseqs[CS40L50_PWR_ON];
	struct regmap *regmap = cs40l50->regmap;
	u32 val;
	int ret;

	if (cs40l50->bst_ipk_ua >= 800000 && cs40l50->bst_ipk_ua <= 4800000) {
		val = cs40l50->bst_ipk_ua / 50000 - 16;

		ret = regmap_write(regmap, CS40L26_BST_IPK_CTL, val);
		if (ret)
			return ret;

		ret = cs_dsp_wseq_write(&cs40l50->dsp, pwr_on, CS40L26_BST_IPK_CTL, val,
					CS_DSP_WSEQ_L16, true);
		if (ret)
			return ret;
	}

	if (cs40l50->bst_ctl_uv >= 2500000 && cs40l50->bst_ctl_uv <= 11000000) {
		val = (cs40l50->bst_ctl_uv - 2500000) / 50000;

		ret = regmap_write(regmap, CS40L26_VBST_CTL_1, val);
		if (ret)
			return ret;

		ret = cs_dsp_wseq_write(&cs40l50->dsp, pwr_on, CS40L26_VBST_CTL_1, val,
					CS_DSP_WSEQ_L16, true);
		if (ret)
			return ret;

		ret = regmap_read(regmap, CS40L26_VBST_CTL_2, &val);
		if (ret)
			return ret;

		val |= CS40L26_BST_CTL_LIM_EN;

		ret = regmap_write(regmap, CS40L26_VBST_CTL_2, val);
		if (ret)
			return ret;

		ret = cs_dsp_wseq_write(&cs40l50->dsp, pwr_on, CS40L26_VBST_CTL_2, val,
					CS_DSP_WSEQ_FULL, true);
		if (ret)
			return ret;
	}

	return 0;
}

static int cs40l26_wseq_update(struct cs40l50 *cs40l50, u32 reg, u32 mask, u32 bits)
{
	u32 val;
	int ret;

	ret = regmap_read(cs40l50->regmap, reg, &val);
	if (ret)
		return ret;

	val = (val & ~mask) | bits;

	ret = regmap_write(cs40l50->regmap, reg, val);
	if (ret)
		return ret;

	return cs_dsp_wseq_write(&cs40l50->dsp, &cs40l50->wseqs[CS40L50_PWR_ON], reg, val,
				 CS_DSP_WSEQ_FULL, true);
}

/* Attenuate instead of pulling a weak battery below the threshold */
static int cs40l26_brownout_config(struct cs40l50 *cs40l50)
{
	int ret;

	if (device_property_present(cs40l50->dev, "cirrus,bst-dcm-disable")) {
		ret = cs40l26_wseq_update(cs40l50, CS40L26_BST_DCM_CTL, CS40L26_BST_DCM_EN, 0);
		if (ret)
			return ret;
	}

	if (cs40l50->vpbr_thld_uv < 2497000 || cs40l50->vpbr_thld_uv > 3874000)
		return 0;

	ret = cs40l26_wseq_update(cs40l50, CS40L26_BLOCK_ENABLES2, 0, CS40L26_VPBR_EN);
	if (ret)
		return ret;

	return cs40l26_wseq_update(cs40l50, CS40L26_VPBR_CONFIG, (u32)~CS40L26_VPBR_KEEP,
				   CS40L26_VPBR_DYNAMICS |
				   (cs40l50->vpbr_thld_uv / 47000 - 51));
}

static const struct {
	const char *ctl;
	u32 min;
	u32 max;
} cs40l26_cal_ctls[CS40L26_NUM_CAL] = {
	/* 100 to 200 Hz */
	[CS40L26_CAL_F0]   = { "F0_OTP_STORED", 100 << CS40L26_F0_SHIFT, 200 << CS40L26_F0_SHIFT },
	[CS40L26_CAL_REDC] = { "REDC_OTP_STORED", 0x34000, 0xD0000 },
	[CS40L26_CAL_Q]    = { "Q_STORED", 0x10000, 0x7FFFFF },
};

static int cs40l26_cal_config(struct cs40l50 *cs40l50)
{
	int i, ret;

	for (i = 0; i < CS40L26_NUM_CAL; i++) {
		ret = cs40l50_ctl_reg(cs40l50, cs40l26_cal_ctls[i].ctl, CS40L26_VIBEGEN_ALGO,
				      &cs40l50->cal_reg[i]);
		if (ret)
			return ret;

		if (!cs40l50->cal[i])
			continue;

		ret = regmap_write(cs40l50->regmap, cs40l50->cal_reg[i], cs40l50->cal[i]);
		if (ret)
			return ret;
	}

	ret = cs40l50_ctl_reg(cs40l50, "XM_RE_EST_STATUS", CS40L26_SVC_ALGO, &cs40l50->svc_re_reg);
	if (!ret)
		ret = cs40l50_ctl_reg(cs40l50, "XM_ERROR_STATUS", CS40L26_SVC_ALGO,
				      &cs40l50->svc_err_reg);
	if (ret)
		return ret;

	return cs40l50_ctl_reg(cs40l50, "SOURCE_ATTENUATION", CS40L26_EXT_ALGO,
			       &cs40l50->attn_reg);
}

static ssize_t cs40l26_cal_show(struct device *dev, char *buf, int i)
{
	struct cs40l50 *cs40l50 = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%#x\n", cs40l50->cal[i]);
}

static ssize_t cs40l26_cal_store(struct device *dev, const char *buf, size_t count, int i)
{
	struct cs40l50 *cs40l50 = dev_get_drvdata(dev);
	u32 val;
	int ret;

	ret = kstrtou32(buf, 0, &val);
	if (ret)
		return ret;

	if (val < cs40l26_cal_ctls[i].min || val > cs40l26_cal_ctls[i].max)
		return -ERANGE;

	cs40l50->cal[i] = val;
	/* The firmware takes the stored values as soon as it runs */
	if (!cs40l50->attn_reg)
		return count;

	ret = pm_runtime_resume_and_get(dev);
	if (ret)
		return ret;

	ret = regmap_write(cs40l50->regmap, cs40l50->cal_reg[i], val);
	pm_runtime_put_autosuspend(dev);

	return ret ?: count;
}

#define CS40L26_CAL_ATTR(_name, _i)							\
static ssize_t _name##_show(struct device *dev, struct device_attribute *attr,		\
			    char *buf)							\
{											\
	return cs40l26_cal_show(dev, buf, _i);						\
}											\
static ssize_t _name##_store(struct device *dev, struct device_attribute *attr,		\
			     const char *buf, size_t count)				\
{											\
	return cs40l26_cal_store(dev, buf, count, _i);					\
}											\
static DEVICE_ATTR_RW(_name)

CS40L26_CAL_ATTR(f0_stored, CS40L26_CAL_F0);
CS40L26_CAL_ATTR(redc_stored, CS40L26_CAL_REDC);
CS40L26_CAL_ATTR(q_stored, CS40L26_CAL_Q);

static ssize_t gain_limit_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct cs40l50 *cs40l50 = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", cs40l50->gain_limit);
}

/* Percent of full scale that an effect at full strength may reach */
static ssize_t gain_limit_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct cs40l50 *cs40l50 = dev_get_drvdata(dev);
	u32 val;
	int ret;

	ret = kstrtou32(buf, 0, &val);
	if (ret)
		return ret;

	if (val > 100)
		return -ERANGE;

	cs40l50->gain_limit = val;

	return count;
}
static DEVICE_ATTR_RW(gain_limit);

/* What the protection algorithm measured: coil resistance estimate and error flags */
static ssize_t protection_status_show(struct device *dev, struct device_attribute *attr,
				      char *buf)
{
	struct cs40l50 *cs40l50 = dev_get_drvdata(dev);
	u32 re, err, eint;
	int ret;

	if (!cs40l50->attn_reg)
		return -ENODATA;

	ret = pm_runtime_resume_and_get(dev);
	if (ret)
		return ret;

	ret = regmap_read(cs40l50->regmap, cs40l50->svc_re_reg, &re);
	if (!ret)
		ret = regmap_read(cs40l50->regmap, cs40l50->svc_err_reg, &err);
	if (!ret)
		ret = regmap_read(cs40l50->regmap, CS40L26_IRQ1_EINT_1, &eint);
	pm_runtime_put_autosuspend(dev);

	return ret ?: sysfs_emit(buf, "re %#x error %#x eint1 %#x\n", re, err, eint);
}
static DEVICE_ATTR_RO(protection_status);

static struct attribute *cs40l26_attrs[] = {
	&dev_attr_f0_stored.attr,
	&dev_attr_redc_stored.attr,
	&dev_attr_q_stored.attr,
	&dev_attr_gain_limit.attr,
	&dev_attr_protection_status.attr,
	NULL
};
static const struct attribute_group cs40l26_group = {
	.attrs = cs40l26_attrs,
};

static int cs40l26_post_run(struct cs40l50 *cs40l50)
{
	struct cs_dsp_wseq *pwr_on = &cs40l50->wseqs[CS40L50_PWR_ON];
	struct regmap *regmap = cs40l50->regmap;
	struct device *dev = cs40l50->dev;
	struct cs_dsp *dsp = &cs40l50->dsp;
	u32 reg, val = 0, base, len;
	int i, ret;

	/* Hand the loaded RAM firmware its initialisation call */
	ret = regmap_update_bits(regmap, CS40L26_PWRMGT_CTL, CS40L26_MEM_RDY,
				 CS40L26_MEM_RDY);
	if (ret)
		return ret;

	ret = cs40l50_ctl_reg(cs40l50, "CALL_RAM_INIT", CS40L26_FW_ALGO, &reg);
	if (ret)
		return ret;

	ret = regmap_write(regmap, reg, 1);
	if (ret)
		return ret;

	ret = cs40l50_wseq_init(cs40l50);
	if (ret)
		return ret;

	ret = cs_dsp_wseq_write(dsp, pwr_on, CS40L26_TST_DAC_MSM_CONFIG,
				CS40L26_SPK_DEFAULT_HIZ_H16, CS_DSP_WSEQ_H16, true);
	if (ret)
		return ret;

	if (cs40l50->revid < CS40L26_REVID_B2) {
		ret = cs_dsp_wseq_multi_write(dsp, pwr_on, cs40l26_a1_errata,
					      ARRAY_SIZE(cs40l26_a1_errata),
					      CS_DSP_WSEQ_FULL, false);
		if (ret)
			return ret;
	}

	/* Start the RAM firmware */
	ret = regmap_write(regmap, CS40L26_CCM_CORE_CONTROL, CS40L26_CCM_CORE_RESET);
	if (ret)
		return ret;

	ret = cs40l50_ctl_reg(cs40l50, "PM_CUR_STATE", CS40L26_PM_ALGO, &reg);
	if (ret)
		return ret;

	for (i = 0; i < 5; i++) {
		ret = cs40l50_dsp_write(dev, regmap, CS40L50_PREVENT_HIBER);
		if (ret)
			return ret;

		ret = regmap_read(regmap, reg, &val);
		if (ret)
			return ret;

		if (val == CS40L26_STATE_ACTIVE || val == CS40L26_STATE_STANDBY)
			break;

		usleep_range(5000, 5100);
	}

	if (i == 5) {
		dev_err(dev, "RAM firmware not starting (state %u)\n", val);
		return -ETIMEDOUT;
	}

	ret = cs40l50_ctl_reg(cs40l50, "HALO_STATE", CS40L26_FW_ALGO, &reg);
	if (ret)
		return ret;

	ret = regmap_read(regmap, reg, &val);
	if (ret)
		return ret;

	if (val != CS40L26_HALO_STATE_RUN) {
		dev_err(dev, "RAM firmware in unexpected state %#x\n", val);
		return -EIO;
	}

	/* DSP-to-host queue */
	ret = cs40l50_ctl_reg(cs40l50, "QUEUE_BASE", CS40L26_MAILBOX_ALGO, &reg);
	if (ret)
		return ret;

	ret = regmap_read(regmap, reg, &base);
	if (ret)
		return ret;

	ret = cs40l50_ctl_reg(cs40l50, "QUEUE_LEN", CS40L26_MAILBOX_ALGO, &reg);
	if (ret)
		return ret;

	ret = regmap_read(regmap, reg, &len);
	if (ret)
		return ret;

	ret = cs40l50_ctl_reg(cs40l50, "QUEUE_RD", CS40L26_MAILBOX_ALGO, &cs40l50->queue_rd);
	if (ret)
		return ret;

	ret = cs40l50_ctl_reg(cs40l50, "NUM_OF_WAVES", CS40L26_VIBEGEN_ALGO,
			      &cs40l50->num_waves_reg);
	if (ret)
		return ret;

	ret = cs40l50_ctl_reg(cs40l50, "TIMEOUT_MS", CS40L26_VIBEGEN_ALGO,
			      &cs40l50->timeout_reg);
	if (ret)
		return ret;

	ret = cs40l50_ctl_reg(cs40l50, "BUZZ_EFFECTS1_BUZZ_FREQ", CS40L26_BUZZGEN_ALGO,
			      &cs40l50->buzz_reg);
	if (ret)
		return ret;

	if (len) {
		cs40l50->queue_base = base;
		cs40l50->queue_end = base + (len - 1) * sizeof(u32);
		ret = cs40l50_ctl_reg(cs40l50, "QUEUE_WT", CS40L26_MAILBOX_ALGO,
				      &cs40l50->queue_wt);
		if (ret)
			return ret;
	}

	ret = cs40l26_boost_config(cs40l50);
	if (ret)
		return ret;

	ret = cs40l26_brownout_config(cs40l50);
	if (ret)
		return ret;

	ret = cs40l26_cal_config(cs40l50);
	if (ret)
		return ret;

	/* Interrupt masks survive hibernation only through the power-on sequence */
	ret = regmap_read(regmap, CS40L26_IRQ1_MASK_1, &val);
	if (ret)
		return ret;

	ret = cs_dsp_wseq_write(dsp, pwr_on, CS40L26_IRQ1_MASK_1, val, CS_DSP_WSEQ_FULL, true);
	if (ret)
		return ret;

	ret = cs_dsp_wseq_write(dsp, pwr_on, CS40L26_IRQ1_MASK_2, 0xFFFFFFFF,
				CS_DSP_WSEQ_FULL, true);
	if (ret)
		return ret;

	if (cs40l50->revid == CS40L26_REVID_B2) {
		ret = cs40l50_dsp_write(dev, regmap, CS40L26_OWT_RESET);
		if (ret)
			return ret;
	}

	dev_info(dev, "CS40L26 RAM firmware %#x running, queue %#x+%u\n",
		 dsp->fw_id, base, len);

	return 0;
}

static const struct cs40l50_variant cs40l50_variant = {
	.type = CS40L50,
	.name = "cs40l50",
	.fw_name = CS40L50_FW,
	.wt_name = CS40L50_WT,
	.mbox_reg = CS40L50_DSP_QUEUE,
	.pm_algo = CS40L50_PM_ALGO,
	.pwr_on_seq = "PM_PWR_ON_SEQ",
	.cp_ready_us = CS40L50_CP_READY_US,
	.irq_chip = &cs40l50_irq_chip,
	.check_id = cs40l50_check_id,
	.init = cs40l50_init,
	.load = cs40l50_load,
	.post_run = cs40l50_post_run,
	.cells = cs40l50_devs,
	.num_cells = ARRAY_SIZE(cs40l50_devs),
};

static const struct cs40l50_variant cs40l26_variant = {
	.type = CS40L26,
	.name = "cs40l26",
	.fw_name = CS40L26_FW,
	.wt_name = CS40L26_WT,
	.mbox_reg = CS40L26_VIRTUAL1_MBOX_1,
	.pm_algo = CS40L26_PM_ALGO,
	.pwr_on_seq = "POWER_ON_SEQUENCE",
	.cp_ready_us = CS40L26_CP_READY_US,
	.irq_chip = &cs40l26_irq_chip,
	.check_id = cs40l26_check_id,
	.init = cs40l26_init,
	.load = cs40l26_load,
	.post_run = cs40l26_post_run,
	.cells = cs40l26_devs,
	.num_cells = ARRAY_SIZE(cs40l26_devs),
};

static int cs40l50_pm_runtime_setup(struct device *dev)
{
	int ret;

	pm_runtime_set_autosuspend_delay(dev, CS40L50_AUTOSUSPEND_MS);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_get_noresume(dev);
	ret = pm_runtime_set_active(dev);
	if (ret)
		return ret;

	return devm_pm_runtime_enable(dev);
}

int cs40l50_probe(struct cs40l50 *cs40l50)
{
	struct device *dev = cs40l50->dev;
	int ret;

	mutex_init(&cs40l50->lock);

	if ((uintptr_t)device_get_match_data(dev) == CS40L26)
		cs40l50->variant = &cs40l26_variant;
	else
		cs40l50->variant = &cs40l50_variant;

	cs40l50->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(cs40l50->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(cs40l50->reset_gpio),
				     "Failed getting reset GPIO\n");

	ret = devm_regulator_bulk_get_enable(dev, ARRAY_SIZE(cs40l50_supplies),
					     cs40l50_supplies);
	if (ret)
		return dev_err_probe(dev, ret, "Failed getting supplies\n");

	/* Ensure minimum reset pulse width */
	usleep_range(CS40L50_RESET_PULSE_US, CS40L50_RESET_PULSE_US + 100);

	gpiod_set_value_cansleep(cs40l50->reset_gpio, 0);

	/* Wait for control port to be ready */
	usleep_range(cs40l50->variant->cp_ready_us, cs40l50->variant->cp_ready_us + 100);

	ret = cs40l50->variant->check_id(cs40l50);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to get part number\n");

	ret = cs40l50->variant->init(cs40l50);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to initialize device\n");

	ret = cs40l50_dsp_init(cs40l50);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to initialize DSP\n");

	ret = cs40l50_pm_runtime_setup(dev);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to initialize runtime PM\n");

	ret = cs40l50_irq_init(cs40l50);
	if (ret)
		return ret;

	ret = request_firmware_nowait(THIS_MODULE, FW_ACTION_UEVENT, cs40l50->variant->fw_name,
				      dev, GFP_KERNEL, cs40l50, cs40l50_request_firmware);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to request %s\n",
				     cs40l50->variant->fw_name);

	pm_runtime_put_autosuspend(dev);

	return 0;
}
EXPORT_SYMBOL_GPL(cs40l50_probe);

int cs40l50_remove(struct cs40l50 *cs40l50)
{
	gpiod_set_value_cansleep(cs40l50->reset_gpio, 1);

	return 0;
}
EXPORT_SYMBOL_GPL(cs40l50_remove);

static int cs40l50_runtime_suspend(struct device *dev)
{
	struct cs40l50 *cs40l50 = dev_get_drvdata(dev);

	return regmap_write(cs40l50->regmap, cs40l50->variant->mbox_reg, CS40L50_ALLOW_HIBER);
}

static int cs40l50_runtime_resume(struct device *dev)
{
	struct cs40l50 *cs40l50 = dev_get_drvdata(dev);

	return cs40l50_dsp_write(dev, cs40l50->regmap, CS40L50_PREVENT_HIBER);
}

/* The bus is gone before the interrupt line is, so silence it first */
static int cs40l50_system_suspend(struct device *dev)
{
	struct cs40l50 *cs40l50 = dev_get_drvdata(dev);
	int ret;

	disable_irq(cs40l50->irq);
	ret = pm_runtime_force_suspend(dev);
	if (ret)
		enable_irq(cs40l50->irq);

	return ret;
}

static int cs40l50_system_resume(struct device *dev)
{
	struct cs40l50 *cs40l50 = dev_get_drvdata(dev);
	int ret;

	ret = pm_runtime_force_resume(dev);
	enable_irq(cs40l50->irq);

	return ret;
}

EXPORT_GPL_DEV_PM_OPS(cs40l50_pm_ops) = {
	SYSTEM_SLEEP_PM_OPS(cs40l50_system_suspend, cs40l50_system_resume)
	RUNTIME_PM_OPS(cs40l50_runtime_suspend, cs40l50_runtime_resume, NULL)
};

MODULE_DESCRIPTION("CS40L50 Advanced Haptic Driver");
MODULE_AUTHOR("James Ogletree, Cirrus Logic Inc. <james.ogletree@cirrus.com>");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("FW_CS_DSP");
