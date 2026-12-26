/* SPDX-License-Identifier: GPL-2.0
 *
 * CS40L50 Advanced Haptic Driver with waveform memory,
 * integrated DSP, and closed-loop algorithms
 *
 * Copyright 2024 Cirrus Logic, Inc.
 *
 * Author: James Ogletree <james.ogletree@cirrus.com>
 */

#ifndef __MFD_CS40L50_H__
#define __MFD_CS40L50_H__

#include <linux/firmware/cirrus/cs_dsp.h>
#include <linux/gpio/consumer.h>
#include <linux/pm.h>
#include <linux/regmap.h>

/* Power Supply Configuration */
#define CS40L50_BLOCK_ENABLES2		0x201C
#define CS40L50_ERR_RLS			0x2034
#define CS40L50_BST_LPMODE_SEL		0x3810
#define CS40L50_DCM_LOW_POWER		0x1
#define CS40L50_OVERTEMP_WARN		0x4000010

/* Interrupts */
#define CS40L50_IRQ1_INT_1		0xE010
#define CS40L50_IRQ1_BASE		CS40L50_IRQ1_INT_1
#define CS40L50_IRQ1_INT_2		0xE014
#define CS40L50_IRQ1_INT_8		0xE02C
#define CS40L50_IRQ1_INT_9		0xE030
#define CS40L50_IRQ1_INT_10		0xE034
#define CS40L50_IRQ1_INT_18		0xE054
#define CS40L50_IRQ1_MASK_1		0xE090
#define CS40L50_IRQ1_MASK_2		0xE094
#define CS40L50_IRQ1_MASK_20		0xE0DC
#define CS40L50_IRQ1_INT_1_OFFSET	(CS40L50_IRQ1_INT_1 - CS40L50_IRQ1_BASE)
#define CS40L50_IRQ1_INT_2_OFFSET	(CS40L50_IRQ1_INT_2 - CS40L50_IRQ1_BASE)
#define CS40L50_IRQ1_INT_8_OFFSET	(CS40L50_IRQ1_INT_8 - CS40L50_IRQ1_BASE)
#define CS40L50_IRQ1_INT_9_OFFSET	(CS40L50_IRQ1_INT_9 - CS40L50_IRQ1_BASE)
#define CS40L50_IRQ1_INT_10_OFFSET	(CS40L50_IRQ1_INT_10 - CS40L50_IRQ1_BASE)
#define CS40L50_IRQ1_INT_18_OFFSET	(CS40L50_IRQ1_INT_18 - CS40L50_IRQ1_BASE)
#define CS40L50_IRQ_MASK_2_OVERRIDE	0xFFDF7FFF
#define CS40L50_IRQ_MASK_20_OVERRIDE	0x15C01000
#define CS40L50_AMP_SHORT_MASK		BIT(31)
#define CS40L50_DSP_QUEUE_MASK		BIT(21)
#define CS40L50_TEMP_ERR_MASK		BIT(31)
#define CS40L50_BST_UVP_MASK		BIT(6)
#define CS40L50_BST_SHORT_MASK		BIT(7)
#define CS40L50_BST_ILIMIT_MASK		BIT(18)
#define CS40L50_UVLO_VDDBATT_MASK	BIT(16)
#define CS40L50_GLOBAL_ERROR_MASK	BIT(15)

enum cs40l50_irq_list {
	CS40L50_DSP_QUEUE_IRQ,
	CS40L50_GLOBAL_ERROR_IRQ,
	CS40L50_UVLO_VDDBATT_IRQ,
	CS40L50_BST_ILIMIT_IRQ,
	CS40L50_BST_SHORT_IRQ,
	CS40L50_BST_UVP_IRQ,
	CS40L50_TEMP_ERR_IRQ,
	CS40L50_AMP_SHORT_IRQ,
	CS40L26_BST_OVP_IRQ,
};

/* DSP */
#define CS40L50_XMEM_PACKED_0		0x2000000
#define CS40L50_XMEM_UNPACKED24_0	0x2800000
#define CS40L50_SYS_INFO_ID		0x25E0000
#define CS40L50_DSP_QUEUE_WT		0x28042C8
#define CS40L50_DSP_QUEUE_RD		0x28042CC
#define CS40L50_NUM_WAVES		0x2805C18
#define CS40L50_CORE_BASE		0x2B80000
#define CS40L50_YMEM_PACKED_0		0x2C00000
#define CS40L50_YMEM_UNPACKED24_0	0x3400000
#define CS40L50_PMEM_0			0x3800000
#define CS40L50_DSP_POLL_US		1000
#define CS40L50_DSP_TIMEOUT_COUNT	100
#define CS40L50_RESET_PULSE_US		2200
#define CS40L50_CP_READY_US		3100
#define CS40L50_AUTOSUSPEND_MS		2000
#define CS40L50_PM_ALGO			0x9F206
#define CS40L50_GLOBAL_ERR_RLS_SET	BIT(11)
#define CS40L50_GLOBAL_ERR_RLS_CLEAR	0

enum cs40l50_wseqs {
	CS40L50_PWR_ON,
	CS40L50_STANDBY,
	CS40L50_ACTIVE,
	CS40L50_NUM_WSEQS,
};

/* DSP Queue */
#define CS40L50_DSP_QUEUE_BASE		0x11004
#define CS40L50_DSP_QUEUE_END		0x1101C
#define CS40L50_DSP_QUEUE		0x11020
#define CS40L50_PREVENT_HIBER		0x2000003
#define CS40L50_ALLOW_HIBER		0x2000004
#define CS40L50_SHUTDOWN		0x2000005
#define CS40L50_SYSTEM_RESET		0x2000007
#define CS40L50_START_I2S		0x3000002
#define CS40L50_OWT_PUSH		0x3000008
#define CS40L50_STOP_PLAYBACK		0x5000000
#define CS40L50_OWT_DELETE		0xD000000

/* Firmware files */
#define CS40L50_FW			"cs40l50.wmfw"
#define CS40L50_WT			"cs40l50.bin"

/* Device */
#define CS40L50_DEVID			0x0
#define CS40L50_REVID			0x4
#define CS40L50_DEVID_A			0x40A50
#define CS40L50_REVID_B0		0xB0

/* CS40L26/27: the predecessor, same HALO core and mailbox command set */
#define CS40L26_TEST_KEY_CTRL		0x40
#define CS40L26_ERROR_RELEASE		0x2034
#define CS40L26_PWRMGT_CTL		0x2900
#define CS40L26_MEM_RDY			BIT(1)
#define CS40L26_REFCLK_INPUT		0x2C04
#define CS40L26_PLL_OPEN_LOOP		BIT(11)
#define CS40L26_PLL_REFCLK_DETECT_0	0x2C28
#define CS40L26_BLOCK_ENABLES2		0x201C
#define CS40L26_VPBR_EN			BIT(12)
#define CS40L26_BST_DCM_CTL		0x381C
#define CS40L26_BST_DCM_EN		BIT(0)
#define CS40L26_VPBR_CONFIG		0x6404
#define CS40L26_VPBR_KEEP		GENMASK(31, 24)
/* Release 5, wait 1, attack rate 2, attack step 1, 9 dB at most: vendor defaults */
#define CS40L26_VPBR_DYNAMICS		0x00AA1900
#define CS40L26_VBST_CTL_1		0x3800
#define CS40L26_VBST_CTL_2		0x3804
#define CS40L26_BST_CTL_LIM_EN		BIT(2)
#define CS40L26_BST_IPK_CTL		0x3808
#define CS40L26_TEST_LBST		0x391C
#define CS40L26_TST_DAC_MSM_CONFIG	0x7404
#define CS40L26_SPK_DEFAULT_HIZ		BIT(28)
#define CS40L26_SPK_DEFAULT_HIZ_H16	0x1133
#define CS40L26_IRQ1_EINT_1		0x10010
#define CS40L26_IRQ1_EINT_2		0x10014
#define CS40L26_IRQ1_MASK_1		0x10110
#define CS40L26_IRQ1_MASK_2		0x10114
#define CS40L26_VIRTUAL1_MBOX_1		0x13020
#define CS40L26_CCM_CORE_CONTROL	0x2BC1000
#define CS40L26_CCM_CORE_KILL		0x80
#define CS40L26_CCM_CORE_RESET		0x281

#define CS40L26_DSP_QUEUE_MASK		BIT(31)
#define CS40L26_AMP_ERR_MASK		BIT(27)
#define CS40L26_TEMP_ERR_MASK		BIT(26)
#define CS40L26_BST_SHORT_MASK		BIT(22)
#define CS40L26_BST_UVP_MASK		BIT(21)
#define CS40L26_BST_OVP_MASK		BIT(20)

#define CS40L26_AMP_SHORT_RLS		1
#define CS40L26_BST_SHORT_RLS		2
#define CS40L26_BST_OVP_RLS		3
#define CS40L26_BST_UVP_RLS		4
#define CS40L26_TEMP_RLS		6

#define CS40L26_DEVID_MASK		GENMASK(23, 0)
#define CS40L26_DEVID_L26A		0x40A260
#define CS40L26_DEVID_L26B		0x40A26B
#define CS40L26_DEVID_L27A		0x40A270
#define CS40L26_DEVID_L27B		0x40A27B
#define CS40L26_REVID_MASK		GENMASK(7, 0)
#define CS40L26_REVID_A1		0xA1
#define CS40L26_REVID_B2		0xB2

/* ROM firmware locations, used before the RAM firmware is loaded */
#define CS40L26_ROM_PM_CUR_STATE	0x2800370
#define CS40L26_ROM_PM_CUR_STATE_B2	0x2801F98
#define CS40L26_ROM_HALO_STATE		0x2800FA8
#define CS40L26_ROM_HALO_STATE_B2	0x2806AF8

#define CS40L26_FW_ALGO			0x1800D4
#define CS40L26_PM_ALGO			0x4F206
#define CS40L26_MAILBOX_ALGO		0x4F203
#define CS40L26_BUZZGEN_ALGO		0x4F202
#define CS40L26_EXT_ALGO		0x4013C
#define CS40L26_SVC_ALGO		0x4F207
#define CS40L26_VIBEGEN_ALGO		0x400BD

#define CS40L26_STATE_SHUTDOWN		1
#define CS40L26_STATE_STANDBY		2
#define CS40L26_STATE_ACTIVE		3
#define CS40L26_HALO_STATE_RUN		2
#define CS40L26_OWT_RESET		0x3000009
#define CS40L26_CP_READY_US		6000

#define CS40L26_FW			"cs40l26.wmfw"
#define CS40L26_WT			"cs40l26.bin"

enum cs40l50_type {
	CS40L50,
	CS40L26,
};

enum cs40l26_cal {
	CS40L26_CAL_F0,
	CS40L26_CAL_REDC,
	CS40L26_CAL_Q,
	CS40L26_NUM_CAL,
};

/* F0 is stored in Q10.14 Hz */
#define CS40L26_F0_SHIFT		14

struct cs40l50;
struct mfd_cell;

/* Per-part register layout and bring-up steps */
struct cs40l50_variant {
	enum cs40l50_type type;
	const char *name;
	const char *fw_name;
	const char *wt_name;
	u32 mbox_reg;
	u32 pm_algo;
	const char *pwr_on_seq;
	unsigned int cp_ready_us;
	const struct regmap_irq_chip *irq_chip;
	int (*check_id)(struct cs40l50 *cs40l50);
	int (*init)(struct cs40l50 *cs40l50);
	int (*load)(struct cs40l50 *cs40l50);
	int (*post_run)(struct cs40l50 *cs40l50);
	const struct mfd_cell *cells;
	int num_cells;
};

struct cs40l50 {
	struct device *dev;
	struct regmap *regmap;
	struct mutex lock;
	struct cs_dsp dsp;
	struct gpio_desc *reset_gpio;
	struct regmap_irq_chip_data *irq_data;
	const struct firmware *fw;
	const struct firmware *bin;
	struct cs_dsp_wseq wseqs[CS40L50_NUM_WSEQS];
	const struct cs40l50_variant *variant;
	int irq;
	u32 devid;
	u32 revid;
	/* DSP-to-host queue, fixed on CS40L50, firmware controls on CS40L26 */
	u32 queue_wt;
	u32 queue_rd;
	u32 queue_base;
	u32 queue_end;
	u32 num_waves_reg;
	/* CS40L26 firmware control addresses, resolved after loading */
	u32 timeout_reg;
	u32 buzz_reg;
	u32 bst_ipk_ua;
	u32 bst_ctl_uv;
	u32 vpbr_thld_uv;
	/* Motor calibration, device tree defaults until user space stores this unit's */
	u32 cal[CS40L26_NUM_CAL];
	u32 cal_reg[CS40L26_NUM_CAL];
	u32 attn_reg;
	u32 svc_re_reg;
	u32 svc_err_reg;
	u32 gain_limit;
};

int cs40l50_ctl_reg(struct cs40l50 *cs40l50, const char *name, unsigned int alg, u32 *reg);

int cs40l50_dsp_write(struct device *dev, struct regmap *regmap, u32 val);
int cs40l50_probe(struct cs40l50 *cs40l50);
int cs40l50_remove(struct cs40l50 *cs40l50);

extern const struct regmap_config cs40l50_regmap;
extern const struct dev_pm_ops cs40l50_pm_ops;

#endif /* __MFD_CS40L50_H__ */
