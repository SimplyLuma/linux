// SPDX-License-Identifier: GPL-2.0
//
// Driver for the Texas Instruments TAS2562 CODEC
// Copyright (C) 2019 Texas Instruments Inc.


#include <linux/module.h>
#include <linux/errno.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/gpio/consumer.h>
#include <linux/regulator/consumer.h>
#include <linux/delay.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>

#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include <sound/soc-dapm.h>
#include <sound/tlv.h>

#include "tas2562.h"

#define TAS2562_FORMATS (SNDRV_PCM_FMTBIT_S16_LE | SNDRV_PCM_FMTBIT_S24_LE |\
			 SNDRV_PCM_FORMAT_S32_LE)

/* DVC equation involves floating point math
 * round(10^(volume in dB/20)*2^30)
 * so create a lookup table for 2dB step
 */
static const unsigned int float_vol_db_lookup[] = {
0x00000d43, 0x000010b2, 0x00001505, 0x00001a67, 0x00002151,
0x000029f1, 0x000034cd, 0x00004279, 0x000053af, 0x0000695b,
0x000084a3, 0x0000a6fa, 0x0000d236, 0x000108a4, 0x00014d2a,
0x0001a36e, 0x00021008, 0x000298c0, 0x000344df, 0x00041d8f,
0x00052e5a, 0x000685c8, 0x00083621, 0x000a566d, 0x000d03a7,
0x0010624d, 0x0014a050, 0x0019f786, 0x0020b0bc, 0x0029279d,
0x0033cf8d, 0x004139d3, 0x00521d50, 0x00676044, 0x0082248a,
0x00a3d70a, 0x00ce4328, 0x0103ab3d, 0x0146e75d, 0x019b8c27,
0x02061b89, 0x028c423f, 0x03352529, 0x0409c2b0, 0x05156d68,
0x06666666, 0x080e9f96, 0x0a24b062, 0x0cc509ab, 0x10137987,
0x143d1362, 0x197a967f, 0x2013739e, 0x28619ae9, 0x32d64617,
0x40000000
};

struct tas2562_data {
	struct snd_soc_component *component;
	struct gpio_desc *sdz_gpio;
	struct regmap *regmap;
	struct device *dev;
	struct i2c_client *client;
	int v_sense_slot;
	int i_sense_slot;
	int volume_lvl;
	int model_id;
	bool dac_powered;
	bool unmuted;
	bool tdm_slots_configured;
	unsigned int asi1_sel;
	unsigned int tdm_cfg2_len;	/* RXWLEN|RXLEN bits, re-forced at power-up */
	bool surya;			/* needs the vendor register setup below */
	int gain_base;			/* per-mode analogue gain (0..0x1c), set by UCM */
};

enum tas256x_model {
	TAS2562,
	TAS2564,
	TAS2110,
};

static int tas2562_set_samplerate(struct tas2562_data *tas2562, int samplerate)
{
	int samp_rate;
	int ramp_rate;

	switch (samplerate) {
	case 7350:
		ramp_rate = TAS2562_TDM_CFG0_RAMPRATE_44_1;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_7305_8KHZ;
		break;
	case 8000:
		ramp_rate = 0;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_7305_8KHZ;
		break;
	case 14700:
		ramp_rate = TAS2562_TDM_CFG0_RAMPRATE_44_1;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_14_7_16KHZ;
		break;
	case 16000:
		ramp_rate = 0;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_14_7_16KHZ;
		break;
	case 22050:
		ramp_rate = TAS2562_TDM_CFG0_RAMPRATE_44_1;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_22_05_24KHZ;
		break;
	case 24000:
		ramp_rate = 0;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_22_05_24KHZ;
		break;
	case 29400:
		ramp_rate = TAS2562_TDM_CFG0_RAMPRATE_44_1;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_29_4_32KHZ;
		break;
	case 32000:
		ramp_rate = 0;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_29_4_32KHZ;
		break;
	case 44100:
		ramp_rate = TAS2562_TDM_CFG0_RAMPRATE_44_1;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_44_1_48KHZ;
		break;
	case 48000:
		ramp_rate = 0;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_44_1_48KHZ;
		break;
	case 88200:
		ramp_rate = TAS2562_TDM_CFG0_RAMPRATE_44_1;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_88_2_96KHZ;
		break;
	case 96000:
		ramp_rate = 0;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_88_2_96KHZ;
		break;
	case 176400:
		ramp_rate = TAS2562_TDM_CFG0_RAMPRATE_44_1;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_176_4_192KHZ;
		break;
	case 192000:
		ramp_rate = 0;
		samp_rate = TAS2562_TDM_CFG0_SAMPRATE_176_4_192KHZ;
		break;
	default:
		dev_info(tas2562->dev, "%s, unsupported sample rate, %d\n",
			__func__, samplerate);
		return -EINVAL;
	}

	snd_soc_component_update_bits(tas2562->component, TAS2562_TDM_CFG0,
		TAS2562_TDM_CFG0_RAMPRATE_MASK,	ramp_rate);
	snd_soc_component_update_bits(tas2562->component, TAS2562_TDM_CFG0,
		TAS2562_TDM_CFG0_SAMPRATE_MASK,	samp_rate);

	return 0;
}

static int tas2562_set_dai_tdm_slot(struct snd_soc_dai *dai,
		unsigned int tx_mask, unsigned int rx_mask,
		int slots, int slot_width)
{
	struct snd_soc_component *component = dai->component;
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(component);
	int left_slot, right_slot;
	int slots_cfg;
	int ret;

	if (!tx_mask) {
		dev_err(component->dev, "tx masks must not be 0\n");
		return -EINVAL;
	}

	if (slots == 1) {
		if (tx_mask != 1)
			return -EINVAL;

		left_slot = 0;
		right_slot = 0;
	} else {
		left_slot = __ffs(tx_mask);
		tx_mask &= ~(1 << left_slot);
		if (tx_mask == 0) {
			right_slot = left_slot;
		} else {
			right_slot = __ffs(tx_mask);
		}
	}

	slots_cfg = (right_slot << TAS2562_RIGHT_SLOT_SHIFT) | left_slot;

	ret = snd_soc_component_write(component, TAS2562_TDM_CFG3, slots_cfg);
	if (ret < 0)
		return ret;

	switch (slot_width) {
	case 16:
		ret = snd_soc_component_update_bits(component,
						    TAS2562_TDM_CFG2,
						    TAS2562_TDM_CFG2_RXLEN_MASK,
						    TAS2562_TDM_CFG2_RXLEN_16B);
		break;
	case 24:
		ret = snd_soc_component_update_bits(component,
						    TAS2562_TDM_CFG2,
						    TAS2562_TDM_CFG2_RXLEN_MASK,
						    TAS2562_TDM_CFG2_RXLEN_24B);
		break;
	case 32:
		ret = snd_soc_component_update_bits(component,
						    TAS2562_TDM_CFG2,
						    TAS2562_TDM_CFG2_RXLEN_MASK,
						    TAS2562_TDM_CFG2_RXLEN_32B);
		break;

	case 0:
		/* Do not change slot width */
		break;
	default:
		dev_err(tas2562->dev, "slot width not supported");
		ret = -EINVAL;
	}

	if (ret < 0)
		return ret;

	ret = snd_soc_component_update_bits(component, TAS2562_TDM_CFG5,
					    TAS2562_TDM_CFG5_VSNS_SLOT_MASK,
					    tas2562->v_sense_slot);
	if (ret < 0)
		return ret;

	ret = snd_soc_component_update_bits(component, TAS2562_TDM_CFG6,
					    TAS2562_TDM_CFG6_ISNS_SLOT_MASK,
					    tas2562->i_sense_slot);
	if (ret < 0)
		return ret;

	tas2562->tdm_slots_configured = true;

	return 0;
}

static int tas2562_set_bitwidth(struct tas2562_data *tas2562, int bitwidth)
{
	unsigned int rx_slot_len;
	unsigned int rx_word_len;
	int ret;
	int val;
	int sense_en;

	switch (bitwidth) {
	case SNDRV_PCM_FORMAT_S16_LE:
		rx_word_len = TAS2562_TDM_CFG2_RXWLEN_16B;
		rx_slot_len = TAS2562_TDM_CFG2_RXLEN_16B;
		break;
	case SNDRV_PCM_FORMAT_S24_LE:
		rx_word_len = TAS2562_TDM_CFG2_RXWLEN_24B;
		rx_slot_len = TAS2562_TDM_CFG2_RXLEN_24B;
		break;
	case SNDRV_PCM_FORMAT_S32_LE:
		rx_word_len = TAS2562_TDM_CFG2_RXWLEN_32B;
		rx_slot_len = TAS2562_TDM_CFG2_RXLEN_32B;
		break;

	default:
		dev_info(tas2562->dev, "Unsupported bitwidth format\n");
		return -EINVAL;
	}

	snd_soc_component_update_bits(tas2562->component, TAS2562_TDM_CFG2,
				      TAS2562_TDM_CFG2_RXWLEN_MASK, rx_word_len);

	/*
	 * Remember the word/slot length bits of TDM_CFG2 so the DAC power-up
	 * event can re-force them straight to the chip. The cached writes here
	 * are unreliable: TDM_CFG2 is shared with the channel-select mux and
	 * the cache keeps disagreeing with silicon, so on one of the two amps
	 * these bits silently kept the chip's 32-bit power-on default, which
	 * makes it wait for twice the bit clock and stay mute.
	 */
	tas2562->tdm_cfg2_len = rx_word_len | rx_slot_len;

	/*
	 * The RX slot length is only ever configured by set_dai_tdm_slot(),
	 * which plain-I2S machine drivers (sm8250.c among them) never call -
	 * leaving it at the chip's 32-bit power-on default. On a 16-bit
	 * stereo I2S link the bus only carries 32 BCLKs per frame, so the
	 * amp waits for 64 and latches a TDM clock error (reg 0x24 bit 2)
	 * instead of playing anything. Verified on-device: the error latches
	 * on every stream, and stops latching once the slot length matches.
	 *
	 * When the machine driver does supply a real TDM slot layout, that
	 * is authoritative - don't second-guess it here.
	 */
	if (tas2562->surya && !tas2562->tdm_slots_configured) {
		ret = snd_soc_component_update_bits(tas2562->component,
						    TAS2562_TDM_CFG2,
						    TAS2562_TDM_CFG2_RXLEN_MASK,
						    rx_slot_len);
		if (ret < 0)
			return ret;
	}

	val = snd_soc_component_read(tas2562->component, TAS2562_PWR_CTRL);
	if (val < 0)
		return val;

	if (val & (1 << TAS2562_VSENSE_POWER_EN))
		sense_en = 0;
	else
		sense_en = TAS2562_TDM_CFG5_VSNS_EN;

	ret = snd_soc_component_update_bits(tas2562->component, TAS2562_TDM_CFG5,
		TAS2562_TDM_CFG5_VSNS_EN, sense_en);
	if (ret < 0)
		return ret;

	if (val & (1 << TAS2562_ISENSE_POWER_EN))
		sense_en = 0;
	else
		sense_en = TAS2562_TDM_CFG6_ISNS_EN;

	ret = snd_soc_component_update_bits(tas2562->component, TAS2562_TDM_CFG6,
		TAS2562_TDM_CFG6_ISNS_EN, sense_en);
	if (ret < 0)
		return ret;

	return 0;
}

static int tas2562_hw_params(struct snd_pcm_substream *substream,
			     struct snd_pcm_hw_params *params,
			     struct snd_soc_dai *dai)
{
	struct snd_soc_component *component = dai->component;
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(component);
	int ret;

	ret = tas2562_set_bitwidth(tas2562, params_format(params));
	if (ret) {
		dev_err(tas2562->dev, "set bitwidth failed, %d\n", ret);
		return ret;
	}

	ret = tas2562_set_samplerate(tas2562, params_rate(params));
	if (ret)
		dev_err(tas2562->dev, "set sample rate failed, %d\n", ret);

	return ret;
}

static int tas2562_set_dai_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	struct snd_soc_component *component = dai->component;
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(component);
	u8 asi_cfg_1 = 0;
	u8 tdm_rx_start_slot = 0;
	int ret;

	switch (fmt & SND_SOC_DAIFMT_INV_MASK) {
	case SND_SOC_DAIFMT_NB_NF:
		asi_cfg_1 = 0;
		break;
	case SND_SOC_DAIFMT_IB_NF:
		asi_cfg_1 |= TAS2562_TDM_CFG1_RX_FALLING;
		break;
	default:
		dev_err(tas2562->dev, "ASI format Inverse is not found\n");
		return -EINVAL;
	}

	ret = snd_soc_component_update_bits(component, TAS2562_TDM_CFG1,
					    TAS2562_TDM_CFG1_RX_EDGE_MASK,
					    asi_cfg_1);
	if (ret < 0) {
		dev_err(tas2562->dev, "Failed to set RX edge\n");
		return ret;
	}
	switch (fmt & SND_SOC_DAIFMT_FORMAT_MASK) {
	case SND_SOC_DAIFMT_LEFT_J:
	case SND_SOC_DAIFMT_DSP_B:
		tdm_rx_start_slot = 0;
		break;
	case SND_SOC_DAIFMT_I2S:
	case SND_SOC_DAIFMT_DSP_A:
		tdm_rx_start_slot = 1;
		break;
	default:
		dev_err(tas2562->dev,
			"DAI Format is not found, fmt=0x%x\n", fmt);
		return -EINVAL;
	}

	ret = snd_soc_component_update_bits(component, TAS2562_TDM_CFG1,
				TAS2562_RX_OFF_MASK, (tdm_rx_start_slot << 1));
	if (ret < 0)
		return ret;

	return 0;
}

static int tas2562_update_pwr_ctrl(struct tas2562_data *tas2562)
{
	struct snd_soc_component *component = tas2562->component;
	unsigned int val;
	int ret;

	if (tas2562->dac_powered)
		val = tas2562->unmuted ?
			TAS2562_ACTIVE : TAS2562_MUTE;
	else
		val = TAS2562_SHUTDOWN;

	/*
	 * Bypass the cache: after a page desync the cache can already hold
	 * the value we are about to set, and a cached update would compare
	 * against it and skip the hardware write - leaving the part in
	 * whatever mode the misdirected traffic put it in. With the bypass
	 * this reads the real register and corrects it if needed.
	 */
	if (tas2562->surya)
		regcache_cache_bypass(tas2562->regmap, true);
	ret = snd_soc_component_update_bits(component, TAS2562_PWR_CTRL,
					    TAS2562_MODE_MASK, val);
	if (tas2562->surya)
		regcache_cache_bypass(tas2562->regmap, false);
	if (ret < 0)
		return ret;

	return 0;
}

static int tas2562_mute(struct snd_soc_dai *dai, int mute, int direction)
{
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(dai->component);

	tas2562->unmuted = !mute;
	return tas2562_update_pwr_ctrl(tas2562);
}

/*
 * tas256x_change_book_page() into book 0x64, write the data, change back
 * to book 0 - see the comment above TAS2562_BOOK_CTL in tas2562.h for why
 * this needs no special regmap support beyond ordinary component writes.
 */
static int tas2562_write_classh_book0x64(struct snd_soc_component *component,
					  unsigned int base_reg,
					  const u8 *data, int len)
{
	int ret, i;

	ret = snd_soc_component_write(component, TAS2562_BOOK_CTL,
				       TAS2562_BOOK_CLASSH);
	if (ret < 0)
		return ret;

	for (i = 0; i < len; i++) {
		ret = snd_soc_component_write(component, base_reg + i, data[i]);
		if (ret < 0)
			return ret;
	}

	/* Back to book 0 - every other register access in this driver assumes it. */
	return snd_soc_component_write(component, TAS2562_BOOK_CTL, 0);
}

/*
 * tas256x_load_init()'s reachable unconditional steps, beyond icn_config()
 * (already added in a prior patch). Same real-world provenance: the
 * downstream tas256x-codec.c source, read directly, not guessed.
 */
static int tas2562_load_init(struct tas2562_data *tas2562)
{
	struct snd_soc_component *component = tas2562->component;
	int ret;

	/* tas256x_set_misc_config(): MISCCONFIGURATIONREG0 = 0xcf */
	ret = snd_soc_component_write(component, TAS2562_MISC_CFG1, 0xcf);
	if (ret < 0)
		return ret;

	/*
	 * tas256x_set_tx_config(): TDMConfigurationReg4, one fixed value per
	 * physical amp. The vendor picks the value by array registration
	 * index (i==0 -> channel_left, else channel_right), which this
	 * board's real devicetree order (tas2562@4c "SPK" probed before
	 * tas2564@4d "EAR") maps 1:1 onto model_id - this board never pairs
	 * two identical chips, so model_id is an exact, not guessed, stand-in
	 * for that index here.
	 */
	switch (tas2562->model_id) {
	case TAS2562:
		ret = snd_soc_component_write(component, TAS2562_TDM_CFG4, 0xf1);
		break;
	case TAS2564:
		ret = snd_soc_component_write(component, TAS2562_TDM_CFG4, 0x11);
		break;
	default:
		ret = 0;
		break;
	}
	if (ret < 0)
		return ret;

	/* tas256x_set_clock_config(): CLOCKCONFIGURATION = 0x0c */
	ret = snd_soc_component_write(component, TAS2562_CLOCK_CFG, 0x0c);
	if (ret < 0)
		return ret;

	/* tas256x_HPF_FF_Bypass(): disable the DC blocker in the forward path */
	ret = snd_soc_component_update_bits(component, TAS2562_PB_CFG1,
					    TAS2562_PB_CFG1_DCBLOCKER_MASK,
					    TAS2562_PB_CFG1_DCBLOCKER_DISABLED);
	if (ret < 0)
		return ret;

	/*
	 * tas256x_HPF_FB_Bypass(): 12-byte HPF reverse-path coefficient
	 * block, always this same constant data in the vendor driver.
	 */
	{
		static const u8 hpf_reverse_path[12] = {
			0x7f, 0xff, 0xff, 0xff,
			0x00, 0x00, 0x00, 0x00,
			0x00, 0x00, 0x00, 0x00,
		};
		int i;

		for (i = 0; i < ARRAY_SIZE(hpf_reverse_path); i++) {
			ret = snd_soc_component_write(component,
						       TAS2562_HPF_CFG + i,
						       hpf_reverse_path[i]);
			if (ret < 0)
				return ret;
		}
	}

	/*
	 * tas256x_set_classH_config(): bulk-loads p_tas256x_classh_d_data, in
	 * the same order as the real table. TESTPAGECONFIGURATION duplicates
	 * TAS2562_ICN_REG13 (same register, same value) in the real vendor
	 * table too - this isn't a mistake, the vendor writes it twice as well.
	 */
	{
		static const u8 classh_headroom[4] = { 0x09, 0x99, 0x99, 0x9a };
		static const u8 classh_hysteresis[4] = { 0x00, 0x00, 0x00, 0x00 };
		static const u8 classh_mtct[4] = { 0x0b, 0x00, 0x00, 0x00 };

		ret = tas2562_write_classh_book0x64(component,
						     TAS2562_CLASSH_HEADROOM,
						     classh_headroom,
						     ARRAY_SIZE(classh_headroom));
		if (ret < 0)
			return ret;
		ret = tas2562_write_classh_book0x64(component,
						     TAS2562_CLASSH_HYSTERESIS,
						     classh_hysteresis,
						     ARRAY_SIZE(classh_hysteresis));
		if (ret < 0)
			return ret;
		ret = tas2562_write_classh_book0x64(component,
						     TAS2562_CLASSH_MTCT,
						     classh_mtct,
						     ARRAY_SIZE(classh_mtct));
		if (ret < 0)
			return ret;
	}
	ret = snd_soc_component_write(component, TAS2562_VBAT_FILTER, 0x38);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_CLASSH_RELEASE_TIMER, 0x3c);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_BOOST_SLOPE, 0x78);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_ICN_REG13, 0x0d);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_CLASSD_CFG3, 0x8e);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_CLASSD_CFG2, 0x49);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_CLASSD_CFG4, 0x21);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_CLASSD_CFG1, 0x80);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_EFFICIENCY_CFG, 0xc1);
	if (ret < 0)
		return ret;

	/*
	 * tas2564_specific() (TAS2564 only): boost_volt_update() sets the
	 * channel gain to 16dBV. TAS2562/TAS2110 get no equivalent call in
	 * the vendor driver (tas_init is NULL for TAS2562; TAS2110 doesn't
	 * exist downstream at all).
	 */
	if (tas2562->model_id == TAS2564) {
		ret = snd_soc_component_update_bits(component, TAS2562_PB_CFG1,
					TAS2562_PB_CFG1_TAS2564_AMPLEVEL_MASK,
					TAS2562_PB_CFG1_TAS2564_AMPLEVEL_16DBV);
		if (ret < 0)
			return ret;
	}

	return 0;
}

/* ---- Live +/-6 dB trim over the per-mode base gains (adjustable via /proc) ----
 *
 * The UCM sets a base analogue gain and digital volume per call/playback mode
 * (earpiece, speakerphone, music, ...). These six /proc knobs add a live trim
 * on top, without editing the config or reloading anything: a value of 0..255
 * maps linearly to -6..+6 dB, 128 being no change. "full" trims both amps,
 * "top"/"bottom" trim one each, and they add. The knobs live in
 * /proc/surya_amp/{full,top,bottom}_{gain,vol}.
 *
 * The two amps are told apart by i2c address: 0x4d is the top one (earpiece /
 * music left channel), 0x4c the bottom (main loudspeaker / music right).
 *
 * WARNING for anything driving these: the trim can push the amps up to +6 dB
 * over the tuned level, and a sustained high level can damage the speakers.
 */
#define TAS_TRIM_MID		128
#define TAS_GAIN_STEPS_6DB	12	/* analogue gain is 0.5 dB per step */
#define TAS_VOL_STEPS_6DB	6	/* digital volume is 1 dB per step */

static u8 trim_full_gain = TAS_TRIM_MID;
static u8 trim_top_gain = TAS_TRIM_MID;
static u8 trim_bottom_gain = TAS_TRIM_MID;
static u8 trim_full_vol = TAS_TRIM_MID;
static u8 trim_top_vol = TAS_TRIM_MID;
static u8 trim_bottom_vol = TAS_TRIM_MID;

static struct tas2562_data *tas_top;	/* i2c 0x4d */
static struct tas2562_data *tas_bottom;	/* i2c 0x4c */
static DEFINE_MUTEX(tas_trim_lock);
static struct proc_dir_entry *tas_proc_dir;

/* /proc value (0..255) -> trim in control steps, centred on 128 = no change. */
static int tas_trim_steps(u8 v, int steps_6db)
{
	return DIV_ROUND_CLOSEST(((int)v - TAS_TRIM_MID) * steps_6db, TAS_TRIM_MID);
}

static bool tas_is_bottom(struct tas2562_data *t)
{
	return t == tas_bottom;
}

/*
 * Write the digital-volume coefficient for a level.
 *
 * The digital volume is one 32-bit coefficient, and the coefficient registers
 * only take a single four-byte burst: written a byte at a time the chip acks
 * every transfer and silently keeps none of them, leaving the volume at zero -
 * which multiplies every sample by zero and mutes the amp, with nothing
 * reporting a fault. It has to be regmap_raw_write() with the cache bypassed,
 * not regmap_bulk_write() (which, with a cache configured, falls back to the
 * byte-at-a-time pattern the hardware ignores).
 */
/*
 * Re-select the chip's page and book from scratch.
 *
 * regmap only writes the page-select register when the target page differs
 * from the one it believes is selected, so once the chip loses its page
 * state (a glitch, an internal reset) every access lands on the wrong page
 * for good: the driver keeps "succeeding" against a page where those
 * offsets mean something else, and the amp powers up configured with
 * garbage - audibly, a power-up that comes out mute and stays mute for
 * every stream until something happens to force a page flip. Measured on
 * the earpiece amp: a raw read of the selector returned 0x82 where regmap
 * believed 0.
 *
 * TI keeps the page-select register at offset 0 of every page, so hopping
 * to another page and back always works no matter what the chip currently
 * has selected. The book register only exists on page 0, so it goes last.
 */
static void tas2562_resync_page(struct tas2562_data *tas2562)
{
	unsigned int dummy;

	regcache_cache_bypass(tas2562->regmap, true);
	regmap_read(tas2562->regmap, TAS2562_PAGE253_REG12, &dummy);
	regmap_read(tas2562->regmap, TAS2562_PB_CFG1, &dummy);
	regmap_write(tas2562->regmap, TAS2562_BOOK_CTL, 0);
	regcache_cache_bypass(tas2562->regmap, false);
}

/*
 * Write a register's cached (i.e. intended) value straight to the part.
 * After a page desync the silicon holds whatever the misdirected writes
 * left there, while the cache still holds what the driver meant: a normal
 * cached update would compare against the cache, decide nothing changed,
 * and skip the hardware write - so read the intention from the cache and
 * force it out raw.
 */
static void tas2562_reassert_cached(struct tas2562_data *tas2562,
				    unsigned int reg)
{
	unsigned int val;

	if (regmap_read(tas2562->regmap, reg, &val) < 0)
		return;

	regcache_cache_bypass(tas2562->regmap, true);
	regmap_write(tas2562->regmap, reg, val);
	regcache_cache_bypass(tas2562->regmap, false);
}

/* The page-0 configuration the amp actually plays by. */
static const unsigned int tas2562_reassert_regs[] = {
	TAS2562_MISC_CFG1,
	TAS2562_TDM_CFG0,
	TAS2562_TDM_CFG1,
	TAS2562_TDM_CFG3,
	TAS2562_TDM_CFG4,
	TAS2562_TDM_CFG5,
	TAS2562_TDM_CFG6,
	TAS2562_BOOST_SLOPE,
	TAS2562_VBAT_FILTER,
	TAS2562_CLASSH_RELEASE_TIMER,
	TAS2562_CLOCK_CFG,
};

static int tas2562_write_dvc(struct tas2562_data *tas2562, int lvl)
{
	__be32 dvc;
	int ret;

	lvl = clamp(lvl, 0, TAS2562_DVC_LEVEL_0DB);
	dvc = cpu_to_be32(float_vol_db_lookup[lvl / 2]);

	regcache_cache_bypass(tas2562->regmap, true);
	ret = regmap_raw_write(tas2562->regmap, TAS2562_DVC_CFG1,
			       &dvc, sizeof(dvc));
	regcache_cache_bypass(tas2562->regmap, false);

	return ret;
}

/*
 * Apply base + trim to the hardware. Called from the mixer put, from /proc, and
 * from the DAC power-up re-assert, so the trimmed value survives a power cycle
 * the same way the mux and slot length do.
 */
static void tas2562_apply_volume(struct tas2562_data *t)
{
	int per = tas_is_bottom(t)
		? tas_trim_steps(trim_bottom_vol, TAS_VOL_STEPS_6DB)
		: tas_trim_steps(trim_top_vol, TAS_VOL_STEPS_6DB);

	tas2562_write_dvc(t, t->volume_lvl +
			  tas_trim_steps(trim_full_vol, TAS_VOL_STEPS_6DB) + per);
}

static void tas2562_apply_gain(struct tas2562_data *t)
{
	int per = tas_is_bottom(t)
		? tas_trim_steps(trim_bottom_gain, TAS_GAIN_STEPS_6DB)
		: tas_trim_steps(trim_top_gain, TAS_GAIN_STEPS_6DB);
	int eff = t->gain_base +
		  tas_trim_steps(trim_full_gain, TAS_GAIN_STEPS_6DB) + per;

	eff = clamp(eff, 0, 0x1c);
	regcache_cache_bypass(t->regmap, true);
	regmap_update_bits(t->regmap, TAS2562_PB_CFG1,
			   TAS2562_PB_CFG1_TAS2564_AMPLEVEL_MASK, eff << 1);
	regcache_cache_bypass(t->regmap, false);
}

/* Set the per-mode digital-volume base (from the mixer) and apply it trimmed. */
static int tas2562_set_volume(struct tas2562_data *tas2562, int volume_lvl)
{
	tas2562->volume_lvl = clamp(volume_lvl, 0, TAS2562_DVC_LEVEL_0DB);
	tas2562_apply_volume(tas2562);

	return 0;
}

/* The analogue amp gain gets the same base+trim treatment as the volume, so it
 * carries a custom get/put rather than writing PB_CFG1 straight from the core. */
static int tas2562_gain_control_get(struct snd_kcontrol *kcontrol,
				    struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(component);

	ucontrol->value.integer.value[0] = tas2562->gain_base;
	return 0;
}

static int tas2562_gain_control_put(struct snd_kcontrol *kcontrol,
				    struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(component);

	tas2562->gain_base = clamp((int)ucontrol->value.integer.value[0], 0, 0x1c);
	tas2562_apply_gain(tas2562);
	return 0;
}

/* --- /proc/surya_amp: the six live trim knobs --- */
static int tas_proc_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%u\n", *(u8 *)m->private);
	return 0;
}

static int tas_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, tas_proc_show, pde_data(inode));
}

static ssize_t tas_proc_write(struct file *file, const char __user *buf,
			      size_t count, loff_t *ppos)
{
	u8 *val = pde_data(file_inode(file));
	u8 v;
	int ret;

	ret = kstrtou8_from_user(buf, count, 0, &v);
	if (ret)
		return ret;

	mutex_lock(&tas_trim_lock);
	*val = v;
	if (tas_top) {
		tas2562_apply_gain(tas_top);
		tas2562_apply_volume(tas_top);
	}
	if (tas_bottom) {
		tas2562_apply_gain(tas_bottom);
		tas2562_apply_volume(tas_bottom);
	}
	mutex_unlock(&tas_trim_lock);

	return count;
}

static const struct proc_ops tas_proc_ops = {
	.proc_open = tas_proc_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
	.proc_write = tas_proc_write,
};

static const struct {
	const char *name;
	u8 *val;
} tas_knobs[] = {
	{ "full_gain",   &trim_full_gain },
	{ "top_gain",    &trim_top_gain },
	{ "bottom_gain", &trim_bottom_gain },
	{ "full_vol",    &trim_full_vol },
	{ "top_vol",     &trim_top_vol },
	{ "bottom_vol",  &trim_bottom_vol },
};

/* Both created and torn down under tas_trim_lock, keyed off the two instances. */
static void tas_register_instance(struct tas2562_data *t)
{
	int i;

	mutex_lock(&tas_trim_lock);
	if (t->client && t->client->addr == 0x4c)
		tas_bottom = t;
	else
		tas_top = t;

	if (!tas_proc_dir) {
		tas_proc_dir = proc_mkdir("surya_amp", NULL);
		if (tas_proc_dir)
			for (i = 0; i < ARRAY_SIZE(tas_knobs); i++)
				proc_create_data(tas_knobs[i].name, 0644,
						 tas_proc_dir, &tas_proc_ops,
						 tas_knobs[i].val);
	}
	mutex_unlock(&tas_trim_lock);
}

static void tas_unregister_instance(struct tas2562_data *t)
{
	mutex_lock(&tas_trim_lock);
	if (tas_top == t)
		tas_top = NULL;
	if (tas_bottom == t)
		tas_bottom = NULL;
	if (tas_proc_dir && !tas_top && !tas_bottom) {
		proc_remove(tas_proc_dir);
		tas_proc_dir = NULL;
	}
	mutex_unlock(&tas_trim_lock);
}

static int tas2562_codec_probe(struct snd_soc_component *component)
{
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(component);
	int ret;

	tas2562->component = component;

	if (tas2562->sdz_gpio)
		gpiod_set_value_cansleep(tas2562->sdz_gpio, 1);

	if (!tas2562->surya)
		return 0;

	/*
	 * Vendor driver writes these unconditionally, for every model,
	 * every profile, on every init (tas256x_icn_config()) - mainline
	 * never touched page 253 (the test/trim page) at all before this.
	 */
	ret = snd_soc_component_write(component, TAS2562_ICN_REG13, 0x0d);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_ICN_REG25, 0x80);
	if (ret < 0)
		return ret;

	/*
	 * The chip powers up with a digital volume of zero - every sample is
	 * multiplied by 0, so the amp plays absolute silence no matter how
	 * healthy the rest of the pipeline looks. The regmap defaults used to
	 * claim otherwise, which made it worse: a userspace write of the unity
	 * value would match the (wrong) cached one and get dropped, leaving the
	 * hardware muted forever. Set it explicitly.
	 */
	ret = tas2562_set_volume(tas2562, TAS2562_DVC_LEVEL_0DB);
	if (ret < 0)
		return ret;

	return tas2562_load_init(tas2562);
}

#ifdef CONFIG_PM
static int tas2562_suspend(struct snd_soc_component *component)
{
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(component);

	regcache_cache_only(tas2562->regmap, true);
	regcache_mark_dirty(tas2562->regmap);

	if (tas2562->sdz_gpio)
		gpiod_set_value_cansleep(tas2562->sdz_gpio, 0);

	return 0;
}

static int tas2562_resume(struct snd_soc_component *component)
{
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(component);

	if (tas2562->sdz_gpio)
		gpiod_set_value_cansleep(tas2562->sdz_gpio, 1);

	regcache_cache_only(tas2562->regmap, false);

	return regcache_sync(tas2562->regmap);
}
#else
#define tas2562_suspend NULL
#define tas2562_resume NULL
#endif

static const char * const tas2562_ASI1_src[] = {
	"I2C offset", "Left", "Right", "LeftRightDiv2",
};

static SOC_ENUM_SINGLE_DECL(tas2562_ASI1_src_enum, TAS2562_TDM_CFG2, 4,
			    tas2562_ASI1_src);

/*
 * Remember the channel selection so it can be re-asserted from the DAC
 * power-up event. Setting it here alone is not reliable: when a machine
 * driver applies it while the codec is runtime-suspended (idle, cache-only,
 * reset asserted) - which is exactly what UCM does at profile-activation
 * time - the write does not survive the resume, and the mux lands on the
 * I2C-offset/mute code, silently killing that channel.
 */
static int tas2562_asi1_sel_put(struct snd_kcontrol *kcontrol,
				struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_dapm_context *dapm =
		snd_soc_dapm_kcontrol_to_dapm(kcontrol);
	struct snd_soc_component *component =
		snd_soc_dapm_to_component(dapm);
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(component);

	tas2562->asi1_sel = ucontrol->value.enumerated.item[0];

	return snd_soc_dapm_put_enum_double(kcontrol, ucontrol);
}

static const struct snd_kcontrol_new tas2562_asi1_mux =
	SOC_DAPM_ENUM_EXT("ASI1 Source", tas2562_ASI1_src_enum,
			  snd_soc_dapm_get_enum_double, tas2562_asi1_sel_put);

/*
 * tas256x_reg.bin's PRE_POWER_UP block for this board (dev_idx 1 / SPK /
 * TAS2562 only - see tas2562.h). Same register written statically by
 * load_init() get a different, playback-time value here; that's the real
 * vendor sequence, not a mistake.
 */
static int tas2562_pre_power_up(struct snd_soc_component *component)
{
	int ret;

	ret = snd_soc_component_write(component, TAS2562_PRE_PWR_REG30, 0x1d);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_ICN_REG13, 0x0d);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_PAGE253_REG12, 0xc0);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_PAGE253_REG46, 0x1f);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_CLASSD_CFG2, 0x08);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_PAGE0_REG3E, 0x00);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_MISC_CFG1, 0xca);
	if (ret < 0)
		return ret;
	return snd_soc_component_write(component, TAS2562_PAGE1_REG21, 0x08);
}

/* tas256x_reg.bin's POST_SHUTDOWN block for this board (dev_idx 1 / SPK / TAS2562 only). */
static int tas2562_post_shutdown(struct snd_soc_component *component)
{
	int ret;

	ret = snd_soc_component_write(component, TAS2562_ICN_REG13, 0x0d);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_PAGE253_REG12, 0x00);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_PAGE253_REG46, 0x1f);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_CLASSD_CFG2, 0x28);
	if (ret < 0)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_PAGE0_REG3E, 0x10);
	if (ret < 0)
		return ret;
	return snd_soc_component_write(component, TAS2562_MISC_CFG1, 0xcf);
}

static int tas2562_dac_event(struct snd_soc_dapm_widget *w,
			     struct snd_kcontrol *kcontrol, int event)
{
	struct snd_soc_component *component =
					snd_soc_dapm_to_component(w->dapm);
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(component);
	int ret = 0;

	switch (event) {
	case SND_SOC_DAPM_POST_PMU:
		if (!tas2562->surya) {
			tas2562->dac_powered = true;
			return tas2562_update_pwr_ctrl(tas2562);
		}
		tas2562_resync_page(tas2562);
		{
			int i;

			for (i = 0; i < ARRAY_SIZE(tas2562_reassert_regs); i++)
				tas2562_reassert_cached(tas2562,
						tas2562_reassert_regs[i]);
		}
		/*
		 * MISC_CFG2 is never written by the driver, so there is no
		 * cached intention to reassert - but a misdirected write can
		 * still have clobbered it, and both amps read 0x22 there in
		 * every audibly-working state (its power-on default). Put the
		 * default back explicitly.
		 */
		regcache_cache_bypass(tas2562->regmap, true);
		regmap_write(tas2562->regmap, TAS2562_MISC_CFG2, 0x22);
		regcache_cache_bypass(tas2562->regmap, false);
		if (tas2562->model_id == TAS2562) {
			ret = tas2562_pre_power_up(component);
			if (ret < 0)
				return ret;
		}
		/*
		 * Re-force the whole configurable part of TDM_CFG2 now that the
		 * chip is powered and the stream is up - the channel-select mux
		 * (bits 5:4) and the RX word/slot length (bits 3:0). This is the
		 * only point where the write is reliable.
		 *
		 * The cache must be bypassed. TDM_CFG2 is written by three paths
		 * (the DAPM mux, set_bitwidth from hw_params, and this) and the
		 * regmap cache keeps disagreeing with silicon, so a normal cached
		 * update_bits sees the cache "already correct" and skips the real
		 * write - which left the mux muted on one amp and the slot length
		 * at the chip's 32-bit power-on default on another (a TDM clock
		 * error, mute). Forcing the full field straight to the part on
		 * every DAC power-up sidesteps the whole coherence problem.
		 */
		regcache_cache_bypass(tas2562->regmap, true);
		ret = regmap_update_bits(tas2562->regmap, TAS2562_TDM_CFG2,
					 TAS2562_ASI1_SEL_MASK |
					 TAS2562_TDM_CFG2_RXWLEN_MASK |
					 TAS2562_TDM_CFG2_RXLEN_MASK,
					 (tas2562->asi1_sel <<
					  TAS2562_ASI1_SEL_SHIFT) |
					 tas2562->tdm_cfg2_len);
		regcache_cache_bypass(tas2562->regmap, false);
		if (ret < 0)
			return ret;
		/* Re-force the trimmed gain and volume too, same cache reason. */
		tas2562_apply_gain(tas2562);
		tas2562_apply_volume(tas2562);
		tas2562->dac_powered = true;
		ret = tas2562_update_pwr_ctrl(tas2562);
		/*
		 * The part has just left software shutdown into mute. Give the
		 * class-D stage and its bias time to settle before anything
		 * unmutes it; the unmute used to follow within microseconds.
		 */
		if (ret >= 0)
			usleep_range(15000, 20000);
		break;
	case SND_SOC_DAPM_PRE_PMD:
		tas2562->dac_powered = false;
		ret = tas2562_update_pwr_ctrl(tas2562);
		if (ret < 0)
			return ret;
		if (tas2562->surya && tas2562->model_id == TAS2562)
			ret = tas2562_post_shutdown(component);
		break;
	default:
		dev_err(tas2562->dev, "Not supported evevt\n");
		return -EINVAL;
	}

	return ret;
}

static int tas2562_volume_control_get(struct snd_kcontrol *kcontrol,
				      struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(component);

	ucontrol->value.integer.value[0] = tas2562->volume_lvl;
	return 0;
}

static int tas2562_volume_control_put(struct snd_kcontrol *kcontrol,
				      struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(component);
	int ret, index;

	if (tas2562->volume_lvl == ucontrol->value.integer.value[0])
		return 0;

	index = ucontrol->value.integer.value[0] / 2;
	if (index < 0 || index >= ARRAY_SIZE(float_vol_db_lookup))
		return -EINVAL;

	ret = tas2562_set_volume(tas2562, ucontrol->value.integer.value[0]);
	if (ret)
		return ret;

	return 1;
}

/* Digital Volume Control. From 0 dB to -110 dB in 1 dB steps */
static const DECLARE_TLV_DB_SCALE(dvc_tlv, -11000, 100, 0);

static DECLARE_TLV_DB_SCALE(tas2562_dac_tlv, 850, 50, 0);

static const struct snd_kcontrol_new isense_switch =
	SOC_DAPM_SINGLE("Switch", TAS2562_PWR_CTRL, TAS2562_ISENSE_POWER_EN,
			1, 1);

static const struct snd_kcontrol_new vsense_switch =
	SOC_DAPM_SINGLE("Switch", TAS2562_PWR_CTRL, TAS2562_VSENSE_POWER_EN,
			1, 1);

static int tas2562_volume_put_bytes(struct snd_kcontrol *kcontrol,
				      struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct tas2562_data *tas2562 = snd_soc_component_get_drvdata(component);
	int ret, index;
	u32 reg_val;

	if (tas2562->volume_lvl == ucontrol->value.integer.value[0])
		return 0;

	index = ucontrol->value.integer.value[0] / 2;
	if (index < 0 || index >= ARRAY_SIZE(float_vol_db_lookup))
		return -EINVAL;

	reg_val = float_vol_db_lookup[index];

	/*
	 * The device applies the 32-bit coefficient to the playback path on
	 * the write to DVC_CFG4 (the LSB, book 0 page 2 reg 0x0F), so the
	 * bytes must be written MSB first and DVC_CFG4 last. Writing CFG4
	 * first latches a mix of the previous coefficient's upper bytes and
	 * the new LSB instead of the requested value.
	 */
	ret = snd_soc_component_write(component, TAS2562_DVC_CFG1,
				      ((reg_val >> 24) & 0xff));
	if (ret)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_DVC_CFG2,
				      ((reg_val >> 16) & 0xff));
	if (ret)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_DVC_CFG3,
				      ((reg_val >> 8) & 0xff));
	if (ret)
		return ret;
	ret = snd_soc_component_write(component, TAS2562_DVC_CFG4,
				      (reg_val & 0xff));
	if (ret)
		return ret;

	tas2562->volume_lvl = ucontrol->value.integer.value[0];

	return 1;
}

static const struct snd_kcontrol_new tas2562_snd_controls[] = {
	SOC_SINGLE_TLV("Amp Gain Volume", TAS2562_PB_CFG1, 1, 0x1c, 0,
		       tas2562_dac_tlv),
	SOC_SINGLE_EXT_TLV("Digital Volume Control", TAS2562_DVC_CFG1, 0, 110, 0,
			   tas2562_volume_control_get, tas2562_volume_put_bytes,
			   dvc_tlv),
};

static const struct snd_kcontrol_new tas2562_surya_controls[] = {
	SOC_SINGLE_EXT_TLV("Amp Gain Volume", SND_SOC_NOPM, 0, 0x1c, 0,
			   tas2562_gain_control_get, tas2562_gain_control_put,
			   tas2562_dac_tlv),
	/*
	 * Capped at the last entry of float_vol_db_lookup[] rather than the 110
	 * this used to advertise: the table holds 55 entries and is indexed by
	 * volume/2, so 110 indexed one past its end - and alsactl cheerfully
	 * restores a stored 110 on every boot, reading whatever happens to
	 * follow the table and writing it to the amp as a volume.
	 */
	SOC_SINGLE_EXT_TLV("Digital Volume Control", TAS2562_DVC_CFG1, 0,
			   TAS2562_DVC_LEVEL_0DB, 0,
			   tas2562_volume_control_get, tas2562_volume_control_put,
			   dvc_tlv),
};

static const struct snd_soc_dapm_widget tas2110_dapm_widgets[] = {
	SND_SOC_DAPM_AIF_IN("ASI1", "ASI1 Playback", 0, SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_MUX("ASI1 Sel", SND_SOC_NOPM, 0, 0, &tas2562_asi1_mux),
	SND_SOC_DAPM_DAC_E("DAC", NULL, SND_SOC_NOPM, 0, 0, tas2562_dac_event,
			   SND_SOC_DAPM_POST_PMU | SND_SOC_DAPM_PRE_PMD),
	SND_SOC_DAPM_OUTPUT("OUT"),
};

static const struct snd_soc_dapm_route tas2110_audio_map[] = {
	{"ASI1 Sel", "I2C offset", "ASI1"},
	{"ASI1 Sel", "Left", "ASI1"},
	{"ASI1 Sel", "Right", "ASI1"},
	{"ASI1 Sel", "LeftRightDiv2", "ASI1"},
	{ "DAC", NULL, "ASI1 Sel" },
	{ "OUT", NULL, "DAC" },
};

static const struct snd_soc_component_driver soc_component_dev_tas2110 = {
	.probe			= tas2562_codec_probe,
	.suspend		= tas2562_suspend,
	.resume			= tas2562_resume,
	.controls		= tas2562_snd_controls,
	.num_controls		= ARRAY_SIZE(tas2562_snd_controls),
	.dapm_widgets		= tas2110_dapm_widgets,
	.num_dapm_widgets	= ARRAY_SIZE(tas2110_dapm_widgets),
	.dapm_routes		= tas2110_audio_map,
	.num_dapm_routes	= ARRAY_SIZE(tas2110_audio_map),
	.idle_bias_on		= 1,
	.use_pmdown_time	= 1,
	.endianness		= 1,
};

static const struct snd_soc_dapm_widget tas2562_dapm_widgets[] = {
	SND_SOC_DAPM_AIF_IN("ASI1", "ASI1 Playback", 0, SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_MUX("ASI1 Sel", SND_SOC_NOPM, 0, 0, &tas2562_asi1_mux),
	SND_SOC_DAPM_DAC_E("DAC", NULL, SND_SOC_NOPM, 0, 0, tas2562_dac_event,
			   SND_SOC_DAPM_POST_PMU | SND_SOC_DAPM_PRE_PMD),
	SND_SOC_DAPM_SWITCH("ISENSE", TAS2562_PWR_CTRL, 3, 1, &isense_switch),
	SND_SOC_DAPM_SWITCH("VSENSE", TAS2562_PWR_CTRL, 2, 1, &vsense_switch),
	SND_SOC_DAPM_SIGGEN("VMON"),
	SND_SOC_DAPM_SIGGEN("IMON"),
	SND_SOC_DAPM_OUTPUT("OUT"),
};

static const struct snd_soc_dapm_route tas2562_audio_map[] = {
	{"ASI1 Sel", "I2C offset", "ASI1"},
	{"ASI1 Sel", "Left", "ASI1"},
	{"ASI1 Sel", "Right", "ASI1"},
	{"ASI1 Sel", "LeftRightDiv2", "ASI1"},
	{ "DAC", NULL, "ASI1 Sel" },
	{ "OUT", NULL, "DAC" },
	{"ISENSE", "Switch", "IMON"},
	{"VSENSE", "Switch", "VMON"},
};

static const struct snd_soc_component_driver soc_component_dev_tas2562 = {
	.probe			= tas2562_codec_probe,
	.suspend		= tas2562_suspend,
	.resume			= tas2562_resume,
	.controls		= tas2562_snd_controls,
	.num_controls		= ARRAY_SIZE(tas2562_snd_controls),
	.dapm_widgets		= tas2562_dapm_widgets,
	.num_dapm_widgets	= ARRAY_SIZE(tas2562_dapm_widgets),
	.dapm_routes		= tas2562_audio_map,
	.num_dapm_routes	= ARRAY_SIZE(tas2562_audio_map),
	.idle_bias_on		= 1,
	.use_pmdown_time	= 1,
	.endianness		= 1,
};

static const struct snd_soc_component_driver soc_component_dev_surya = {
	.probe			= tas2562_codec_probe,
	.suspend		= tas2562_suspend,
	.resume			= tas2562_resume,
	.controls		= tas2562_surya_controls,
	.num_controls		= ARRAY_SIZE(tas2562_surya_controls),
	.dapm_widgets		= tas2562_dapm_widgets,
	.num_dapm_widgets	= ARRAY_SIZE(tas2562_dapm_widgets),
	.dapm_routes		= tas2562_audio_map,
	.num_dapm_routes	= ARRAY_SIZE(tas2562_audio_map),
	.idle_bias_on		= 1,
	.use_pmdown_time	= 1,
	.endianness		= 1,
};

static const struct snd_soc_dai_ops tas2562_speaker_dai_ops = {
	.hw_params	= tas2562_hw_params,
	.set_fmt	= tas2562_set_dai_fmt,
	.set_tdm_slot	= tas2562_set_dai_tdm_slot,
	.mute_stream	= tas2562_mute,
	.no_capture_mute = 1,
};

static const struct snd_soc_dai_ops tas2562_surya_dai_ops = {
	.hw_params	= tas2562_hw_params,
	.set_fmt	= tas2562_set_dai_fmt,
	.set_tdm_slot	= tas2562_set_dai_tdm_slot,
	.mute_stream	= tas2562_mute,
	/* unmute when the stream's data starts, not at prepare */
	.mute_unmute_on_trigger = 1,
	.no_capture_mute = 1,
};

static struct snd_soc_dai_driver tas2562_dai[] = {
	{
		.name = "tas2562-amplifier",
		.id = 0,
		.playback = {
			.stream_name    = "ASI1 Playback",
			.channels_min   = 2,
			.channels_max   = 2,
			.rates      = SNDRV_PCM_RATE_8000_192000,
			.formats    = TAS2562_FORMATS,
		},
		.capture = {
			.stream_name    = "ASI1 Capture",
			.channels_min   = 0,
			.channels_max   = 2,
			.rates		= SNDRV_PCM_RATE_8000_192000,
			.formats	= TAS2562_FORMATS,
		},
		.ops = &tas2562_speaker_dai_ops,
	},
};

static struct snd_soc_dai_driver tas2562_surya_dai[] = {
	{
		.name = "tas2562-amplifier",
		.id = 0,
		.playback = {
			.stream_name    = "ASI1 Playback",
			.channels_min   = 2,
			.channels_max   = 2,
			.rates      = SNDRV_PCM_RATE_8000_192000,
			.formats    = TAS2562_FORMATS,
		},
		.capture = {
			.stream_name    = "ASI1 Capture",
			.channels_min   = 0,
			.channels_max   = 2,
			.rates		= SNDRV_PCM_RATE_8000_192000,
			.formats	= TAS2562_FORMATS,
		},
		.ops = &tas2562_surya_dai_ops,
	},
};

static const struct regmap_range_cfg tas2562_ranges[] = {
	{
		.range_min = 0,
		.range_max = 5 * 128,
		.selector_reg = TAS2562_PAGE_CTRL,
		.selector_mask = 0xff,
		.selector_shift = 0,
		.window_start = 0,
		.window_len = 128,
	},
};

static const struct reg_default tas2562_reg_defaults[] = {
	{ TAS2562_PAGE_CTRL, 0x00 },
	{ TAS2562_SW_RESET, 0x00 },
	{ TAS2562_PWR_CTRL, 0x0e },
	{ TAS2562_PB_CFG1, 0x20 },
	{ TAS2562_TDM_CFG0, 0x09 },
	{ TAS2562_TDM_CFG1, 0x02 },
	{ TAS2562_DVC_CFG1, 0x40 },
	{ TAS2562_DVC_CFG2, 0x40 },
	{ TAS2562_DVC_CFG3, 0x00 },
	{ TAS2562_DVC_CFG4, 0x00 },
};

static const struct regmap_config tas2562_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,

	.max_register = 5 * 128,
	.cache_type = REGCACHE_RBTREE,
	.reg_defaults = tas2562_reg_defaults,
	.num_reg_defaults = ARRAY_SIZE(tas2562_reg_defaults),
	.ranges = tas2562_ranges,
	.num_ranges = ARRAY_SIZE(tas2562_ranges),
};

static const struct regmap_range_cfg tas2562_surya_ranges[] = {
	{
		.range_min = 0,
		/*
		 * Widened to cover page 253 (the vendor "test"/trim page) -
		 * the vendor driver's tas256x_icn_config() unconditionally
		 * writes two registers there on every init, which mainline
		 * never replicated.
		 */
		.range_max = 254 * 128,
		.selector_reg = TAS2562_PAGE_CTRL,
		.selector_mask = 0xff,
		.selector_shift = 0,
		.window_start = 0,
		.window_len = 128,
	},
};

static const struct regmap_config tas2562_surya_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,

	.max_register = 254 * 128,
	/*
	 * No reg_defaults. They only ever seeded the cache - they are never
	 * written to the part - and they did not match what the hardware
	 * actually powers up with, so regmap would drop a write as redundant
	 * whenever the value happened to equal the bogus default. That is how
	 * the amp gain silently stayed at its minimum while the mixer control
	 * happily reported the value userspace had asked for. With no defaults
	 * the cache is populated from real reads and cannot lie.
	 */
	.cache_type = REGCACHE_RBTREE,
	.ranges = tas2562_surya_ranges,
	.num_ranges = ARRAY_SIZE(tas2562_surya_ranges),
};

static int tas2562_parse_dt(struct tas2562_data *tas2562)
{
	struct device *dev = tas2562->dev;
	int ret = 0;

	tas2562->sdz_gpio = devm_gpiod_get_optional(dev, "shutdown", tas2562->surya ? GPIOD_OUT_LOW :
						GPIOD_OUT_HIGH);
	if (IS_ERR(tas2562->sdz_gpio)) {
		if (PTR_ERR(tas2562->sdz_gpio) == -EPROBE_DEFER)
			return -EPROBE_DEFER;

		tas2562->sdz_gpio = NULL;
	}

	/*
	 * The shut-down property is deprecated but needs to be checked for
	 * backwards compatibility.
	 */
	if (tas2562->sdz_gpio == NULL) {
		tas2562->sdz_gpio = devm_gpiod_get_optional(dev, "shut-down",
							      tas2562->surya ? GPIOD_OUT_LOW :
						GPIOD_OUT_HIGH);
		if (IS_ERR(tas2562->sdz_gpio)) {
			if (PTR_ERR(tas2562->sdz_gpio) == -EPROBE_DEFER)
				return -EPROBE_DEFER;

			tas2562->sdz_gpio = NULL;
		}
	}

	if (tas2562->model_id == TAS2110)
		return ret;

	ret = fwnode_property_read_u32(dev->fwnode, "ti,imon-slot-no",
			&tas2562->i_sense_slot);
	if (ret) {
		dev_err(dev, "Property %s is missing setting default slot\n",
			"ti,imon-slot-no");
		tas2562->i_sense_slot = 0;
	}


	ret = fwnode_property_read_u32(dev->fwnode, "ti,vmon-slot-no",
			&tas2562->v_sense_slot);
	if (ret) {
		dev_info(dev, "Property %s is missing setting default slot\n",
			"ti,vmon-slot-no");
		tas2562->v_sense_slot = 2;
	}

	if (tas2562->v_sense_slot < tas2562->i_sense_slot) {
		dev_err(dev, "Vsense slot must be greater than Isense slot\n");
		return -EINVAL;
	}

	return ret;
}

static const struct i2c_device_id tas2562_id[] = {
	{ .name = "tas2562", .driver_data = TAS2562 },
	{ .name = "tas2564", .driver_data = TAS2564 },
	{ .name = "tas2110", .driver_data = TAS2110 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, tas2562_id);

static int tas2562_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct tas2562_data *data;
	int ret;

	data = devm_kzalloc(dev, sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	data->client = client;
	data->dev = &client->dev;
	data->model_id = (uintptr_t)i2c_get_match_data(client);
	data->surya = of_machine_is_compatible("xiaomi,surya");
	/* Register default is 0x40400000, this is closest */
	data->volume_lvl = (ARRAY_SIZE(float_vol_db_lookup) - 1) * 2;

	tas2562_parse_dt(data);

	/*
	 * Force a real hardware reset pulse instead of just requesting the
	 * shutdown line as "high" - the GPIO may already have been high
	 * (bootloader, a previous kernel boot, or a previous session) in
	 * which case the amp would never actually go through power-on
	 * reset and would keep whatever register state it already had.
	 * This early in boot the amp's own supply rail may not have been
	 * stable for long yet, so use a more generous settle time than
	 * the vendor driver's own (userspace-triggered, well after boot)
	 * 20ms/20ms sequence.
	 */
	if (data->surya && data->sdz_gpio) {
		gpiod_set_value_cansleep(data->sdz_gpio, 0);
		msleep(100);
		gpiod_set_value_cansleep(data->sdz_gpio, 1);
		msleep(100);
	}

	data->regmap = devm_regmap_init_i2c(client, data->surya ?
					    &tas2562_surya_regmap_config :
					    &tas2562_regmap_config);
	if (IS_ERR(data->regmap)) {
		ret = PTR_ERR(data->regmap);
		dev_err(dev, "failed to allocate register map: %d\n", ret);
		return ret;
	}

	dev_set_drvdata(&client->dev, data);

	/* Sane analogue-gain base (vendor 16 dBV) until UCM/alsactl sets it. */
	data->gain_base = 0x0d;

	if (data->surya)
		ret = devm_snd_soc_register_component(dev,
						      &soc_component_dev_surya,
						      tas2562_surya_dai,
						      ARRAY_SIZE(tas2562_surya_dai));
	else if (data->model_id == TAS2110)
		ret = devm_snd_soc_register_component(dev,
						      &soc_component_dev_tas2110,
						      tas2562_dai,
						      ARRAY_SIZE(tas2562_dai));
	else
		ret = devm_snd_soc_register_component(dev,
						      &soc_component_dev_tas2562,
						      tas2562_dai,
						      ARRAY_SIZE(tas2562_dai));
	if (ret)
		return ret;

	if (data->surya)
		tas_register_instance(data);

	return 0;
}

static void tas2562_remove(struct i2c_client *client)
{
	struct tas2562_data *data = dev_get_drvdata(&client->dev);

	if (data->surya)
		tas_unregister_instance(data);
}

#ifdef CONFIG_OF
static const struct of_device_id tas2562_of_match[] = {
	{ .compatible = "ti,tas2562", },
	{ .compatible = "ti,tas2564", },
	{ .compatible = "ti,tas2110", },
	{ },
};
MODULE_DEVICE_TABLE(of, tas2562_of_match);
#endif

static struct i2c_driver tas2562_i2c_driver = {
	.driver = {
		.name = "tas2562",
		.of_match_table = of_match_ptr(tas2562_of_match),
	},
	.probe = tas2562_probe,
	.remove = tas2562_remove,
	.id_table = tas2562_id,
};

module_i2c_driver(tas2562_i2c_driver);

MODULE_AUTHOR("Dan Murphy <dmurphy@ti.com>");
MODULE_DESCRIPTION("TAS2562 Audio amplifier driver");
MODULE_LICENSE("GPL");
