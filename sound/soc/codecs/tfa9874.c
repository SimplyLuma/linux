// SPDX-License-Identifier: GPL-2.0-only
/*
 * Driver for the NXP TFA9874 (TFA2 family, N1C0 die) class-D speaker
 * amplifier, operated without the CoolFlux DSP.
 *
 * The TFA9874 contains a CoolFlux DSP which needs an undocumented vendor
 * firmware container to run. This driver keeps the DSP bypassed and feeds
 * the I2S input straight to the amplifier, so the speaker protection
 * (excursion and thermal modelling) is not available. Keep the volume
 * moderate.
 *
 * Die power-on correction sequences are transcribed from the NXP vendor
 * driver (tfa_init.c, tfa9874_specific()). The TDM/I2S interface and the
 * boost/current-sense configuration are transcribed from the vendor
 * profile container shipped on the Realme 6 Pro (RMX2061):
 * /vendor/firmware/tfa98xx.cnt.
 *
 * Copyright (C) 2026 Davide Ariel Rossolato
 * Register sequences Copyright (C) 2014-2020 NXP Semiconductors
 */

#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

#define TFA9874_SYS_CTRL			0x00
#define TFA9874_SYS_CTRL_PWDN			0
#define TFA9874_SYS_CTRL_AMPE			3
#define TFA9874_SYS_CTRL_DCA			4
#define TFA9874_SYS_CTRL1			0x01
#define TFA9874_SYS_CTRL1_MANSCONF		2
#define TFA9874_AUDIO_CTRL			0x02
#define TFA9874_AUDIO_CTRL_AUDFS_MSK		GENMASK(3, 0)
#define TFA9874_REVISION			0x03
#define TFA9874_REVISION_ID_MSK			GENMASK(7, 0)
#define TFA9874_REVISION_ID			0x74

#define TFA9874_STATUS_FIRST			0x10
#define TFA9874_STATUS_LAST			0x17

#define TFA9874_KEY1				0x0f
#define TFA9874_KEY1_UNLOCK			0x5a6b
#define TFA9874_MTP_KEY2			0xa1
#define TFA9874_MTP_KEY2_UNLOCK			0x005a
#define TFA9874_MTP_KEY2_ACK			0xa0

#define TFA9874_TDM_CFG0			0x20
#define TFA9874_TDM_CFG0_TDME			4
#define TFA9874_TDM_CFG0_TDMMODE			5
#define TFA9874_TDM_CFG0_TDMNBCK_MSK		GENMASK(15, 12)
#define TFA9874_TDM_CFG1			0x21
#define TFA9874_TDM_CFG1_TDMSLOTS_MSK		GENMASK(3, 0)
#define TFA9874_TDM_CFG1_TDMSLLN_MSK		GENMASK(8, 4)
#define TFA9874_TDM_CFG2			0x22
#define TFA9874_TDM_CFG2_TDMSSIZE_MSK		GENMASK(6, 2)
#define TFA9874_TDM_CFG3			0x23
#define TFA9874_TDM_CFG3_TDMSPKE			0
#define TFA9874_TDM_CFG3_TDMCSE			3
#define TFA9874_TDM_CFG3_TDMVSE			4
#define TFA9874_TDM_CFG6			0x26
#define TFA9874_TDM_CFG6_TDMSPKS_MSK		GENMASK(3, 0)
#define TFA9874_TDM_CFG6_TDMCSS_MSK		GENMASK(15, 12)
#define TFA9874_TDM_CFG7			0x27
#define TFA9874_TDM_CFG7_TDMVSS_MSK		GENMASK(3, 0)

struct tfa9874 {
	struct regmap *regmap;
};

struct tfa9874_rev {
	unsigned int rev;
	const struct reg_sequence *init;
	unsigned int num_init;
};

struct tfa9874_field {
	unsigned int reg;
	unsigned int mask;
	unsigned int val;
};

/*
 * Correction of the power-on defaults, taken verbatim from the NXP vendor
 * driver (tfa9874_specific()). The values differ per die revision.
 */
static const struct reg_sequence tfa9874_rev_0a74_init[] = {
	{ 0x02, 0x22a8 }, { 0x51, 0x0020 }, { 0x52, 0x57dc },
	{ 0x58, 0x16a4 }, { 0x61, 0x0110 }, { 0x66, 0x0701 },
	{ 0x6f, 0x00a3 }, { 0x70, 0x07f8 }, { 0x73, 0x0007 },
	{ 0x74, 0x5068 }, { 0x75, 0x0d28 }, { 0x83, 0x0594 },
	{ 0x84, 0x0001 }, { 0x85, 0x0001 }, { 0x88, 0x0000 },
	{ 0xc4, 0x2001 },
};

static const struct reg_sequence tfa9874_rev_0b74_init[] = {
	{ 0x02, 0x22a8 }, { 0x51, 0x0020 }, { 0x52, 0x57dc },
	{ 0x58, 0x16a4 }, { 0x61, 0x0110 }, { 0x66, 0x0701 },
	{ 0x6f, 0x00a3 }, { 0x70, 0x07f8 }, { 0x73, 0x0047 },
	{ 0x74, 0x5068 }, { 0x75, 0x0d28 }, { 0x83, 0x0595 },
	{ 0x84, 0x0001 }, { 0x85, 0x0001 }, { 0x88, 0x0000 },
	{ 0xc4, 0x2001 },
};

static const struct reg_sequence tfa9874_rev_0c74_init[] = {
	{ 0x02, 0x22c8 }, { 0x52, 0x57dc }, { 0x53, 0x003e },
	{ 0x56, 0x0400 }, { 0x61, 0x0110 }, { 0x6f, 0x00a5 },
	{ 0x70, 0x07f8 }, { 0x73, 0x0047 }, { 0x74, 0x5098 },
	{ 0x75, 0x8d28 }, { 0x80, 0x0000 }, { 0x83, 0x0799 },
	{ 0x84, 0x0081 },
};

static const struct tfa9874_rev tfa9874_revs[] = {
	{ 0x0a74, tfa9874_rev_0a74_init, ARRAY_SIZE(tfa9874_rev_0a74_init) },
	{ 0x0b74, tfa9874_rev_0b74_init, ARRAY_SIZE(tfa9874_rev_0b74_init) },
	{ 0x0c74, tfa9874_rev_0c74_init, ARRAY_SIZE(tfa9874_rev_0c74_init) },
};

/*
 * Bitfield values taken from the vendor profile container shipped on the
 * Realme 6 Pro (tfa98xx.cnt, profile MUSIC_48000). These are the settings
 * the stock amplifier configuration runs with, including the I2S input
 * framing (16-bit slots, speaker audio in slot 1) and the boost/current
 * sense tuning.
 */
static const struct tfa9874_field tfa9874_container_cfg[] = {
	/* TDM/I2S interface */
	{ 0x02, 0x07e0, 0x0020 },	/* FRACTDEL = 1 */
	{ 0x20, 0xf000, 0xf000 },	/* TDMNBCK = 15 */
	{ 0x21, 0x01f0, 0x00f0 },	/* TDMSLLN = 15 */
	{ 0x21, 0x000f, 0x0001 },	/* TDMSLOTS = 1 */
	{ 0x22, 0x007c, 0x0004 },	/* TDMSSIZE = 1 */
	{ 0x23, 0x0008, 0x0008 },	/* TDMCSE = 1 */
	{ 0x23, 0x0010, 0x0000 },	/* TDMVSE = 0 */
	{ 0x26, 0x000f, 0x0001 },	/* TDMSPKS = 1 */
	{ 0x26, 0xf000, 0x0000 },	/* TDMCSS = 0 */
	{ 0x27, 0x000f, 0x0002 },	/* TDMVSS = 2 */
	{ 0x61, 0x003c, 0x0028 },	/* TDMDCG = 10 */
	{ 0x68, 0x0007, 0x0001 },	/* TDMSRCMAP = 1 */
	{ 0x68, 0x0018, 0x0010 },	/* TDMSRCAS = 2 */
	{ 0x68, 0x0060, 0x0040 },	/* TDMSRCBS = 2 */
	/* boost converter */
	{ 0x66, 0x0001, 0x0001 },	/* dcdc pfm 20 kHz limit */
	{ 0x70, 0x0080, 0x0000 },	/* DCCV = 0 */
	{ 0x70, 0x0078, 0x0048 },	/* DCMCC = 9 */
	{ 0x74, 0x0008, 0x0000 },	/* DCTRACK = 0 */
	{ 0x74, 0x03e0, 0x0100 },	/* DCTRIP = 16 */
	{ 0x74, 0x3e00, 0x0000 },	/* DCHOLD = 0 */
	{ 0x74, 0x8000, 0x8000 },	/* ignore voutcomp86 */
	{ 0x75, 0x3e00, 0x1300 },	/* DCTRIPT = 19 */
	{ 0x76, 0xfe00, 0x6000 },	/* DCVOS = 12 */
	{ 0xc4, 0x2000, 0x0000 },	/* test bst ocp = 0 */
	/* current/voltage sense */
	{ 0x58, 0x03e0, 0x0010 },	/* pwm delay = 1 */
	{ 0x6f, 0x0380, 0x0080 },	/* pwms clip lvl = 1 */
	{ 0x6f, 0x0020, 0x0020 },	/* enbl cursense comp */
	{ 0x83, 0x003f, 0x001c },	/* cs ktemp = 28 */
	{ 0x83, 0x07c0, 0x00c0 },	/* cs ktemp2 = 3 */
	{ 0x84, 0x07c0, 0x0020 },	/* cs adc offset = 1 */
	{ 0x85, 0x0002, 0x0000 },	/* cs classd tran skip = 0 */
	{ 0x88, 0x0003, 0x0000 },	/* volsense pwm sel = 0 */
	{ 0x8f, 0x0001, 0x0000 },	/* enbl vs adc = 0 */
	{ 0xf8, 0xe000, 0xc000 },	/* temp gain = 6 */
	{ 0xf8, 0x03c0, 0x03c0 },	/* temp offset = 15 */
	{ 0x64, 0xc000, 0x4000 },	/* lpm1 mode = 1 */
};

static bool tfa9874_volatile_reg(struct device *dev, unsigned int reg)
{
	/*
	 * SYS_CTRL1 holds MANSCONF, which the internal manager consumes
	 * and self-clears: it must never be served from the register cache
	 * or re-arming it becomes a no-op after the first power-up.
	 */
	if (reg == TFA9874_SYS_CTRL1)
		return true;

	return reg >= TFA9874_STATUS_FIRST && reg <= TFA9874_STATUS_LAST;
}

static bool tfa9874_writeable_reg(struct device *dev, unsigned int reg)
{
	if (reg == TFA9874_SYS_CTRL1)
		return true;

	return reg != TFA9874_REVISION && !tfa9874_volatile_reg(dev, reg);
}

static const struct regmap_config tfa9874_regmap = {
	.reg_bits	= 8,
	.val_bits	= 16,

	.max_register	= 0xff,
	.writeable_reg	= tfa9874_writeable_reg,
	.volatile_reg	= tfa9874_volatile_reg,
	.cache_type	= REGCACHE_MAPLE,
};

static int tfa9874_power_event(struct snd_soc_dapm_widget *w,
			       struct snd_kcontrol *kcontrol, int event)
{
	struct snd_soc_component *component = snd_soc_dapm_to_component(w->dapm);

	/*
	 * The hardware manager only leaves its wait-for-I2C-settings state
	 * after MANSCONF is set, and the bit self-clears once consumed.
	 * Re-arm it on every power-up (while PWDN is still set), like
	 * probe() does for the first one. Without this every stream after
	 * the first stays silent: the manager never starts the boost
	 * converter, even though DAPM and the ADSP graph are all up.
	 */
	if (event & SND_SOC_DAPM_PRE_PMU)
		return snd_soc_component_update_bits(component,
						   TFA9874_SYS_CTRL1,
						   BIT(TFA9874_SYS_CTRL1_MANSCONF),
						   BIT(TFA9874_SYS_CTRL1_MANSCONF));

	return 0;
}

static const struct snd_soc_dapm_widget tfa9874_dapm_widgets[] = {
	SND_SOC_DAPM_OUTPUT("OUT"),
	SND_SOC_DAPM_SUPPLY("POWER", TFA9874_SYS_CTRL,
			    TFA9874_SYS_CTRL_PWDN, 1, tfa9874_power_event,
			    SND_SOC_DAPM_PRE_PMU),
	SND_SOC_DAPM_OUT_DRV("AMPE", TFA9874_SYS_CTRL,
			     TFA9874_SYS_CTRL_AMPE, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY("BOOST", TFA9874_SYS_CTRL,
				    TFA9874_SYS_CTRL_DCA, 0, NULL, 0),
	SND_SOC_DAPM_AIF_IN("AIFIN", "HiFi Playback", 0, SND_SOC_NOPM, 0, 0),
};

static const struct snd_soc_dapm_route tfa9874_dapm_routes[] = {
	{ "OUT", NULL, "AMPE" },
	{ "AMPE", NULL, "POWER" },
	{ "AMPE", NULL, "BOOST" },
	{ "AMPE", NULL, "AIFIN" },
};

static const struct snd_soc_component_driver tfa9874_component = {
	.dapm_widgets		= tfa9874_dapm_widgets,
	.num_dapm_widgets	= ARRAY_SIZE(tfa9874_dapm_widgets),
	.dapm_routes		= tfa9874_dapm_routes,
	.num_dapm_routes	= ARRAY_SIZE(tfa9874_dapm_routes),
	.use_pmdown_time	= 1,
	.endianness		= 1,
};

/* Indexed by the AUDFS field value */
static const unsigned int tfa9874_rates[] = {
	8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000
};

static int tfa9874_find_sample_rate(unsigned int rate)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(tfa9874_rates); ++i)
		if (tfa9874_rates[i] == rate)
			return i;

	return -EINVAL;
}

static int tfa9874_hw_params(struct snd_pcm_substream *substream,
			     struct snd_pcm_hw_params *params,
			     struct snd_soc_dai *dai)
{
	struct snd_soc_component *component = dai->component;
	int sr, ret;

	sr = tfa9874_find_sample_rate(params_rate(params));
	if (sr < 0)
		return sr;

	ret = snd_soc_component_update_bits(component, TFA9874_AUDIO_CTRL,
					    TFA9874_AUDIO_CTRL_AUDFS_MSK,
					    FIELD_PREP(TFA9874_AUDIO_CTRL_AUDFS_MSK, sr));
	if (ret < 0)
		return ret;

	return 0;
}

static int tfa9874_set_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	switch (fmt & SND_SOC_DAIFMT_FORMAT_MASK) {
	case SND_SOC_DAIFMT_I2S:
		break;
	default:
		return -EINVAL;
	}

	if ((fmt & SND_SOC_DAIFMT_CLOCK_PROVIDER_MASK) != SND_SOC_DAIFMT_CBC_CFC)
		return -EINVAL;

	return 0;
}

static const struct snd_soc_dai_ops tfa9874_dai_ops = {
	.hw_params	= tfa9874_hw_params,
	.set_fmt	= tfa9874_set_fmt,
};

static struct snd_soc_dai_driver tfa9874_dai = {
	.name = "tfa9874-hifi",
	.playback = {
		.stream_name	= "HiFi Playback",
		.formats	= SNDRV_PCM_FMTBIT_S16_LE,
		.rates		= SNDRV_PCM_RATE_8000_48000,
		.rate_min	= 8000,
		.rate_max	= 48000,
		.channels_min	= 1,
		.channels_max	= 2,
	},
	.ops = &tfa9874_dai_ops,
};

static int tfa9874_write_fields(struct regmap *regmap,
				const struct tfa9874_field *fields,
				unsigned int num_fields)
{
	unsigned int i;
	int ret;

	for (i = 0; i < num_fields; i++) {
		ret = regmap_update_bits(regmap, fields[i].reg,
					 fields[i].mask, fields[i].val);
		if (ret)
			return ret;
	}

	return 0;
}

static int tfa9874_init(struct regmap *regmap, const struct tfa9874_rev *rev)
{
	int ret;

	/* Unlock the hidden registers and the MTP key */
	ret = regmap_write(regmap, TFA9874_KEY1, TFA9874_KEY1_UNLOCK);
	if (ret)
		return ret;

	ret = regmap_write(regmap, TFA9874_MTP_KEY2, TFA9874_MTP_KEY2_UNLOCK);
	if (ret)
		return ret;

	ret = regmap_write(regmap, TFA9874_MTP_KEY2_ACK, TFA9874_MTP_KEY2_UNLOCK);
	if (ret)
		return ret;

	/* Per die revision power-on corrections */
	ret = regmap_multi_reg_write(regmap, rev->init, rev->num_init);
	if (ret)
		return ret;

	/* Vendor profile configuration (I2S input, boost, current sense) */
	ret = tfa9874_write_fields(regmap, tfa9874_container_cfg,
				   ARRAY_SIZE(tfa9874_container_cfg));
	if (ret)
		return ret;

	/* Enable the TDM input interface in slave mode */
	ret = regmap_update_bits(regmap, TFA9874_TDM_CFG0,
				 BIT(TFA9874_TDM_CFG0_TDMMODE),
				 FIELD_PREP(TFA9874_TDM_CFG0_TDMNBCK_MSK, 0));
	if (ret)
		return ret;

	ret = regmap_set_bits(regmap, TFA9874_TDM_CFG0,
			      BIT(TFA9874_TDM_CFG0_TDME));
	if (ret)
		return ret;

	/* Enable the speaker audio sink */
	ret = regmap_set_bits(regmap, TFA9874_TDM_CFG3,
			      BIT(TFA9874_TDM_CFG3_TDMSPKE));
	if (ret)
		return ret;

	/*
	 * Tell the hardware manager that the I2C configuration is complete,
	 * otherwise it never leaves the wait-for-settings state. The
	 * amplifier stays powered down until DAPM clears PWDN.
	 */
	ret = regmap_set_bits(regmap, TFA9874_SYS_CTRL1,
			      BIT(TFA9874_SYS_CTRL1_MANSCONF));
	if (ret)
		return ret;

	/* Relock the hidden registers */
	return regmap_write(regmap, TFA9874_KEY1, 0x0000);
}

static int tfa9874_i2c_probe(struct i2c_client *i2c)
{
	struct device *dev = &i2c->dev;
	struct gpio_desc *reset_gpiod;
	struct tfa9874 *tfa9874;
	const struct tfa9874_rev *rev = NULL;
	unsigned int revision, i;
	int ret;

	tfa9874 = devm_kzalloc(dev, sizeof(*tfa9874), GFP_KERNEL);
	if (!tfa9874)
		return -ENOMEM;

	tfa9874->regmap = devm_regmap_init_i2c(i2c, &tfa9874_regmap);
	if (IS_ERR(tfa9874->regmap))
		return dev_err_probe(dev, PTR_ERR(tfa9874->regmap),
				     "Failed to initialize regmap\n");

	i2c_set_clientdata(i2c, tfa9874);

	reset_gpiod = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(reset_gpiod))
		return dev_err_probe(dev, PTR_ERR(reset_gpiod),
				     "Failed to get reset GPIO\n");

	if (reset_gpiod) {
		fsleep(1000);
		gpiod_set_value_cansleep(reset_gpiod, 0);
		fsleep(1000);
	}

	ret = regmap_read(tfa9874->regmap, TFA9874_REVISION, &revision);
	if (ret)
		return dev_err_probe(dev, ret,
				     "Failed to read revision register\n");

	if (FIELD_GET(TFA9874_REVISION_ID_MSK, revision) != TFA9874_REVISION_ID)
		return dev_err_probe(dev, -ENODEV,
				     "Unexpected device revision 0x%04x\n",
				     revision);

	for (i = 0; i < ARRAY_SIZE(tfa9874_revs); i++) {
		if (tfa9874_revs[i].rev == revision) {
			rev = &tfa9874_revs[i];
			break;
		}
	}

	if (!rev)
		return dev_err_probe(dev, -ENODEV,
				     "Unsupported die revision 0x%04x\n",
				     revision);

	dev_info(dev, "TFA9874 die revision 0x%04x\n", revision);

	ret = tfa9874_init(tfa9874->regmap, rev);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to initialize device\n");

	return devm_snd_soc_register_component(dev, &tfa9874_component,
					       &tfa9874_dai, 1);
}

static const struct of_device_id tfa9874_of_match[] = {
	{ .compatible = "nxp,tfa9874" },
	{ }
};
MODULE_DEVICE_TABLE(of, tfa9874_of_match);

static const struct i2c_device_id tfa9874_i2c_id[] = {
	{ .name = "tfa9874" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, tfa9874_i2c_id);

static struct i2c_driver tfa9874_i2c_driver = {
	.driver = {
		.name = "tfa9874",
		.of_match_table = tfa9874_of_match,
	},
	.probe = tfa9874_i2c_probe,
	.id_table = tfa9874_i2c_id,
};
module_i2c_driver(tfa9874_i2c_driver);

MODULE_DESCRIPTION("ASoC NXP TFA9874 (TFA2, DSP-less) amplifier driver");
MODULE_AUTHOR("Davide Ariel Rossolato <arielrossolato@gmail.com>");
MODULE_LICENSE("GPL");

