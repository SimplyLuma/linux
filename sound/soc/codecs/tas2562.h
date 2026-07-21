/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * tas2562.h - ALSA SoC Texas Instruments TAS2562 Mono Audio Amplifier
 *
 * Copyright (C) 2019 Texas Instruments Incorporated -  https://www.ti.com
 *
 * Author: Dan Murphy <dmurphy@ti.com>
 */

#ifndef __TAS2562_H__
#define __TAS2562_H__

#define TAS2562_PAGE_CTRL	0x00

#define TAS2562_REG(page, reg)	((page * 128) + reg)

#define TAS2562_SW_RESET	TAS2562_REG(0, 0x01)
#define TAS2562_PWR_CTRL	TAS2562_REG(0, 0x02)
#define TAS2562_PB_CFG1		TAS2562_REG(0, 0x03)
#define TAS2562_MISC_CFG1	TAS2562_REG(0, 0x04)
#define TAS2562_MISC_CFG2	TAS2562_REG(0, 0x05)

#define TAS2562_TDM_CFG0	TAS2562_REG(0, 0x06)
#define TAS2562_TDM_CFG1	TAS2562_REG(0, 0x07)
#define TAS2562_TDM_CFG2	TAS2562_REG(0, 0x08)
#define TAS2562_TDM_CFG3	TAS2562_REG(0, 0x09)
#define TAS2562_TDM_CFG4	TAS2562_REG(0, 0x0a)
#define TAS2562_TDM_CFG5	TAS2562_REG(0, 0x0b)
#define TAS2562_TDM_CFG6	TAS2562_REG(0, 0x0c)
#define TAS2562_TDM_CFG7	TAS2562_REG(0, 0x0d)
#define TAS2562_TDM_CFG8	TAS2562_REG(0, 0x0e)
#define TAS2562_TDM_CFG9	TAS2562_REG(0, 0x0f)
#define TAS2562_TDM_CFG10	TAS2562_REG(0, 0x10)
#define TAS2562_TDM_DET		TAS2562_REG(0, 0x11)
#define TAS2562_REV_ID		TAS2562_REG(0, 0x7d)

/*
 * Vendor "test"/trim page (page 253) registers unconditionally written
 * by the downstream driver's tas256x_icn_config() on every init, for
 * every model, regardless of profile - real meaning undocumented
 * (manufacturer-internal test page), but confirmed via the real vendor
 * source that Android always sets these to these exact values.
 */
#define TAS2562_ICN_REG13	TAS2562_REG(253, 13)
#define TAS2562_ICN_REG25	TAS2562_REG(253, 25)

/*
 * Remaining unconditional steps of the vendor driver's tas256x_load_init(),
 * beyond the icn_config() pair above - same provenance (real tas256x.c
 * source, not guessed).
 */
#define TAS2562_CLOCK_CFG	TAS2562_REG(0, 0x38)
#define TAS2562_BOOST_SLOPE	TAS2562_REG(0, 0x35)
#define TAS2562_VBAT_FILTER	TAS2562_REG(0, 0x3b)
#define TAS2562_CLASSH_RELEASE_TIMER	TAS2562_REG(0, 0x3c)
#define TAS2562_CLASSD_CFG1	TAS2562_REG(253, 0x19)
#define TAS2562_CLASSD_CFG2	TAS2562_REG(253, 0x32)
#define TAS2562_CLASSD_CFG3	TAS2562_REG(253, 0x33)
#define TAS2562_CLASSD_CFG4	TAS2562_REG(253, 0x3f)
#define TAS2562_EFFICIENCY_CFG	TAS2562_REG(253, 0x5f)

/*
 * TAS256X_CLASSHHEADROOM/HYSTERESIS/MTCT live in the vendor's book 0x64,
 * reached via tas256x_change_book_page(): force page->0 (to reach the book
 * register), write the book register, then select the target page. Book 0
 * has no concept in mainline's flat page-only regmap - but the book
 * register (page 0, reg 0x7f) and the page selector (reg 0) are both
 * ordinary book-0 registers, so the switch itself needs no regmap changes,
 * just the right write order. TAS2562_REG(page, reg)'s virtual-address
 * formula is then reused for the book-0x64 pages purely because regmap
 * only tracks "last page selector value written" and has no idea a book
 * even exists - that's exactly what we want here, and is safe because nothing
 * else in this driver ever addresses real book-0 page 5 or page 7.
 */
#define TAS2562_BOOK_CTL	TAS2562_REG(0, 0x7f)
#define TAS2562_BOOK_CLASSH	0x64
#define TAS2562_CLASSH_HEADROOM	TAS2562_REG(7, 0x48)	/* book 0x64 */
#define TAS2562_CLASSH_HYSTERESIS	TAS2562_REG(7, 0x4c)	/* book 0x64 */
#define TAS2562_CLASSH_MTCT	TAS2562_REG(5, 0x4c)	/* book 0x64 */
/* 12-byte HPF reverse-path coefficient block (tas256x_HPF_FB_Bypass()) */
#define TAS2562_HPF_CFG		TAS2562_REG(2, 0x70)

/*
 * PRE_POWER_UP/POST_SHUTDOWN registers from the real tas256x_reg.bin shipped
 * for this board (extracted from the stock ROM, parsed by hand against the
 * vendor's tas256x_fw_ready()/tas256x_add_config()/tas256x_process_block()
 * format - header+config sizes check out exactly against the file's actual
 * size). These are applied by Android only around the DAC's own power
 * transitions (profile blocks selected by the audio HAL), not at probe -
 * load_init() never sees them. Both configs in the file target dev_idx 1
 * (channel_left, i.e. this board's SPK/tas2562 - there is no data at all for
 * dev_idx 2/EAR in this file), so these only apply for TAS2562.
 */
#define TAS2562_PRE_PWR_REG30	TAS2562_REG(0, 0x30)
#define TAS2562_PAGE253_REG12	TAS2562_REG(253, 0x12)
#define TAS2562_PAGE253_REG46	TAS2562_REG(253, 0x46)
#define TAS2562_PAGE0_REG3E	TAS2562_REG(0, 0x3e)
#define TAS2562_PAGE1_REG21	TAS2562_REG(1, 0x21)

#define TAS2562_PB_CFG1_DCBLOCKER_MASK		BIT(6)
#define TAS2562_PB_CFG1_DCBLOCKER_DISABLED	BIT(6)

/* TAS2564-only: tas2564_specific()'s boost_volt_update(), amp level to 16dBV */
#define TAS2562_PB_CFG1_TAS2564_AMPLEVEL_MASK	(0x1f << 1)
#define TAS2562_PB_CFG1_TAS2564_AMPLEVEL_16DBV	(0x0d << 1)

#define TAS2562_RX_OFF_MASK	GENMASK(5, 1)
#define TAS2562_TX_OFF_MASK	GENMASK(3, 1)
#define TAS2562_RIGHT_SLOT_SHIFT 4

/* Page 2 */
#define TAS2562_DVC_CFG1	TAS2562_REG(2, 0x0c)
#define TAS2562_DVC_CFG2	TAS2562_REG(2, 0x0d)
#define TAS2562_DVC_CFG3	TAS2562_REG(2, 0x0e)
#define TAS2562_DVC_CFG4	TAS2562_REG(2, 0x0f)

/*
 * Index into float_vol_db_lookup[] (2 dB per step) that yields unity gain
 * (0x40000000). The table has 55 entries, so this is its last one - note the
 * mixer control advertises a maximum of 110, which would index past the end.
 */
#define TAS2562_DVC_LEVEL_0DB	108

#define TAS2562_RESET	BIT(0)

#define TAS2562_MODE_MASK	GENMASK(1,0)
#define TAS2562_ACTIVE		0x0
#define TAS2562_MUTE		0x1
#define TAS2562_SHUTDOWN	0x2

#define TAS2562_TDM_CFG1_RX_EDGE_MASK	BIT(0)
#define TAS2562_TDM_CFG1_RX_FALLING	1

#define TAS2562_TDM_CFG0_RAMPRATE_MASK		BIT(5)
#define TAS2562_TDM_CFG0_RAMPRATE_44_1		BIT(5)
#define TAS2562_TDM_CFG0_SAMPRATE_MASK		GENMASK(3, 1)
#define TAS2562_TDM_CFG0_SAMPRATE_7305_8KHZ	(0x0 << 1)
#define TAS2562_TDM_CFG0_SAMPRATE_14_7_16KHZ	(0x1 << 1)
#define TAS2562_TDM_CFG0_SAMPRATE_22_05_24KHZ	(0x2 << 1)
#define TAS2562_TDM_CFG0_SAMPRATE_29_4_32KHZ	(0x3 << 1)
#define TAS2562_TDM_CFG0_SAMPRATE_44_1_48KHZ	(0x4 << 1)
#define TAS2562_TDM_CFG0_SAMPRATE_88_2_96KHZ	(0x5 << 1)
#define TAS2562_TDM_CFG0_SAMPRATE_176_4_192KHZ	(0x6 << 1)

#define TAS2562_TDM_CFG2_RIGHT_JUSTIFY	BIT(6)

#define TAS2562_ASI1_SEL_MASK	GENMASK(5, 4)
#define TAS2562_ASI1_SEL_SHIFT	4

#define TAS2562_TDM_CFG2_RXLEN_MASK	GENMASK(1, 0)
#define TAS2562_TDM_CFG2_RXLEN_16B	0x0
#define TAS2562_TDM_CFG2_RXLEN_24B	BIT(0)
#define TAS2562_TDM_CFG2_RXLEN_32B	BIT(1)

#define TAS2562_TDM_CFG2_RXWLEN_MASK	GENMASK(3, 2)
#define TAS2562_TDM_CFG2_RXWLEN_16B	0x0
#define TAS2562_TDM_CFG2_RXWLEN_20B	BIT(2)
#define TAS2562_TDM_CFG2_RXWLEN_24B	BIT(3)
#define TAS2562_TDM_CFG2_RXWLEN_32B	(BIT(2) | BIT(3))

#define TAS2562_VSENSE_POWER_EN		2
#define TAS2562_ISENSE_POWER_EN		3

#define TAS2562_TDM_CFG5_VSNS_EN	BIT(6)
#define TAS2562_TDM_CFG5_VSNS_SLOT_MASK	GENMASK(5, 0)

#define TAS2562_TDM_CFG6_ISNS_EN	BIT(6)
#define TAS2562_TDM_CFG6_ISNS_SLOT_MASK	GENMASK(5, 0)

#endif /* __TAS2562_H__ */
