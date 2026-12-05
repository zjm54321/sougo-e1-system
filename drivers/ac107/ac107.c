// SPDX-License-Identifier: GPL-2.0-only
/*
 * AC107 two-channel ADC, Linux 6.12 ASoC port for Sogou E1.
 * Register definitions, analog setup and sample-rate encodings derived from
 * panjunwen's GPLv2 Tina driver; original sources retained in vendor/.
 * Single-chip I2S capture with an external 256fs MCLK, CPU clock provider.
 */
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include <sound/tlv.h>
#include "ac107.h"

struct ac107_priv {
	struct regmap *regmap;
	struct regulator_bulk_data supplies[2];
	struct gpio_desc *reset;
	unsigned int sysclk;
	bool powered;
};

static bool ac107_volatile_reg(struct device *dev, unsigned int reg)
{
	return reg == CHIP_AUDIO_RST;
}

static const struct regmap_config ac107_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = ADC_DITHER_CTRL,
	.cache_type = REGCACHE_MAPLE,
	.volatile_reg = ac107_volatile_reg,
};

static const DECLARE_TLV_DB_SCALE(ac107_pga_tlv, 0, 100, 0);
static const DECLARE_TLV_DB_SCALE(ac107_dvol_tlv, -11925, 75, 0);

static const struct snd_kcontrol_new ac107_controls[] = {
	SOC_DOUBLE_R_TLV("Mic PGA Capture Volume", ANA_ADC1_CTRL3,
			 ANA_ADC2_CTRL3, 0, 31, 0, ac107_pga_tlv),
	SOC_DOUBLE_R_TLV("ADC Capture Volume", ADC1_DVOL_CTRL,
			 ADC2_DVOL_CTRL, 0, 255, 0, ac107_dvol_tlv),
};

static int ac107_set_sysclk(struct snd_soc_dai *dai, int clk_id,
			   unsigned int freq, int dir)
{
	struct ac107_priv *ac107 = snd_soc_component_get_drvdata(dai->component);

	if (clk_id != 0 || dir != SND_SOC_CLOCK_IN)
		return -EINVAL;
	ac107->sysclk = freq;
	/* Keep PDM-mode PLL clock config (0xa9) intact on Sogou E1. */
	return 0;
}

static int ac107_set_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	struct ac107_priv *ac107 = snd_soc_component_get_drvdata(dai->component);
	unsigned int mode, offset, bclk = 0, lrck = 0;
	int ret;

	/* Board CPU supplies MCLK, BCLK and LRCK. */
	if ((fmt & SND_SOC_DAIFMT_CLOCK_PROVIDER_MASK) != SND_SOC_DAIFMT_CBC_CFC)
		return -EINVAL;
	switch (fmt & SND_SOC_DAIFMT_FORMAT_MASK) {
	case SND_SOC_DAIFMT_I2S:
		mode = 1;
		offset = 1;
		break;
	case SND_SOC_DAIFMT_LEFT_J:
		mode = 1;
		offset = 0;
		break;
	default:
		return -EINVAL;
	}
	switch (fmt & SND_SOC_DAIFMT_INV_MASK) {
	case SND_SOC_DAIFMT_NB_NF:
		break;
	case SND_SOC_DAIFMT_IB_NF:
		bclk = BIT(BCLK_POLARITY);
		break;
	case SND_SOC_DAIFMT_NB_IF:
		lrck = BIT(LRCK_POLARITY);
		break;
	case SND_SOC_DAIFMT_IB_IF:
		bclk = BIT(BCLK_POLARITY);
		lrck = BIT(LRCK_POLARITY);
		break;
	default:
		return -EINVAL;
	}
	ret = regmap_update_bits(ac107->regmap, I2S_CTRL,
				BIT(BCLK_IOEN) | BIT(LRCK_IOEN) | BIT(MCLK_IOEN), 0);
	if (ret)
		return ret;
	ret = regmap_write(ac107->regmap, I2S_FMT_CTRL1,
			   mode << MODE_SEL | offset << TX_OFFSET | BIT(TX_STATE));
	if (ret)
		return ret;
	ret = regmap_update_bits(ac107->regmap, I2S_BCLK_CTRL,
				BIT(BCLK_POLARITY) | BIT(EDGE_TRANSFER), bclk);
	if (ret)
		return ret;
	return regmap_update_bits(ac107->regmap, I2S_LRCK_CTRL1,
				  BIT(LRCK_POLARITY), lrck);
}

static int ac107_hw_params(struct snd_pcm_substream *substream,
			   struct snd_pcm_hw_params *params, struct snd_soc_dai *dai)
{
	static const unsigned int rates[] = {
		8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000,
	};
	struct ac107_priv *ac107 = snd_soc_component_get_drvdata(dai->component);
	struct reg_sequence setup[] = {
		{ PWR_CTRL1, BIT(VREF_ENABLE) },
		{ PWR_CTRL2, 0x55 }, /* Both microphone biases enabled. */
		{ SYSCLK_CTRL, BIT(SYSCLK_EN) }, /* External MCLK, no PLL. */
		{ MOD_CLK_EN, 0x07 },
		{ MOD_RST_CTRL, 0x03 },
		{ I2S_LRCK_CTRL2, 31 }, /* 32 BCLKs per I2S half-frame. */
		{ I2S_FMT_CTRL2, 0x70 }, /* Fixed 32-bit slots, resolution below. */
		{ I2S_FMT_CTRL3, 0x60 },
		{ I2S_TX_CHMP_CTRL1, 0xaa },
		{ I2S_TX_CHMP_CTRL2, 0xaa },
		{ I2S_TX_CTRL1, 1 },
		{ I2S_TX_CTRL2, 3 },
		{ I2S_TX_CTRL3, 0 },
		{ PDM_CTRL, 0 },
		{ DMIC_EN, 0 },
		{ HPF_EN, 3 },
		{ ADC_DIG_EN, 7 },
		{ ANA_ADC1_CTRL5, BIT(RX1_GLOBAL_EN) },
		{ ANA_ADC2_CTRL5, BIT(RX2_GLOBAL_EN) },
	};
	unsigned int width = params_width(params), i;
	int ret;

	if (params_channels(params) != 2 || ac107->sysclk != params_rate(params) * 256)
		return -EINVAL;
	for (i = 0; i < ARRAY_SIZE(rates); i++)
		if (params_rate(params) == rates[i])
			break;
	if (i == ARRAY_SIZE(rates) || (width != 16 && width != 24 && width != 32))
		return -EINVAL;
	ret = regmap_multi_reg_write(ac107->regmap, setup, ARRAY_SIZE(setup));
	if (ret)
		return ret;
	ret = regmap_write(ac107->regmap, ADC_SPRC, i);
	if (ret)
		return ret;
	ret = regmap_update_bits(ac107->regmap, I2S_FMT_CTRL2, 7, width / 4 - 1);
	if (ret)
		return ret;
	ret = regmap_update_bits(ac107->regmap, PWR_CTRL1,
				BIT(VREF_FSU_DISABLE), BIT(VREF_FSU_DISABLE));
	if (ret)
		return ret;
	return regmap_update_bits(ac107->regmap, I2S_CTRL,
		BIT(SDO_EN) | BIT(TXEN) | BIT(GEN), BIT(SDO_EN) | BIT(TXEN) | BIT(GEN));
}

static int ac107_hw_free(struct snd_pcm_substream *substream, struct snd_soc_dai *dai)
{
	struct ac107_priv *ac107 = snd_soc_component_get_drvdata(dai->component);
	int ret;

	ret = regmap_update_bits(ac107->regmap, I2S_CTRL, BIT(TXEN) | BIT(GEN), 0);
	if (ret)
		return ret;
	return regmap_write(ac107->regmap, ADC_DIG_EN, 0);
}

static const struct snd_soc_dai_ops ac107_dai_ops = {
	.set_sysclk = ac107_set_sysclk,
	.set_fmt = ac107_set_fmt,
	.hw_params = ac107_hw_params,
	.hw_free = ac107_hw_free,
};

static struct snd_soc_dai_driver ac107_dai = {
	.name = "ac107-hifi",
	.capture = {
		.stream_name = "Capture",
		.channels_min = 2,
		.channels_max = 2,
		.rates = SNDRV_PCM_RATE_8000_48000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE | SNDRV_PCM_FMTBIT_S24_LE |
			   SNDRV_PCM_FMTBIT_S32_LE,
	},
	.ops = &ac107_dai_ops,
};

static int ac107_suspend(struct snd_soc_component *component)
{
	struct ac107_priv *ac107 = snd_soc_component_get_drvdata(component);
	int ret;

	regcache_cache_only(ac107->regmap, true);
	regcache_mark_dirty(ac107->regmap);
	ret = regulator_bulk_disable(ARRAY_SIZE(ac107->supplies), ac107->supplies);
	if (ret) {
		regcache_cache_only(ac107->regmap, false);
		return ret;
	}
	ac107->powered = false;
	gpiod_set_value_cansleep(ac107->reset, 1);
	return 0;
}

static int ac107_resume(struct snd_soc_component *component)
{
	struct ac107_priv *ac107 = snd_soc_component_get_drvdata(component);
	int ret;

	ret = regulator_bulk_enable(ARRAY_SIZE(ac107->supplies), ac107->supplies);
	if (ret)
		return ret;
	ac107->powered = true;
	gpiod_set_value_cansleep(ac107->reset, 0);
	msleep(20);
	regcache_cache_only(ac107->regmap, false);
	return regcache_sync(ac107->regmap);
}

static const struct snd_soc_component_driver ac107_component = {
	.controls = ac107_controls,
	.num_controls = ARRAY_SIZE(ac107_controls),
	.suspend = ac107_suspend,
	.resume = ac107_resume,
	.endianness = 1,
};

static void ac107_power_off(void *data)
{
	struct ac107_priv *ac107 = data;

	gpiod_set_value_cansleep(ac107->reset, 1);
	if (ac107->powered)
		regulator_bulk_disable(ARRAY_SIZE(ac107->supplies), ac107->supplies);
}

static int ac107_i2c_probe(struct i2c_client *i2c)
{
	struct device *dev = &i2c->dev;
	struct ac107_priv *ac107;
	unsigned int chipid, gain = 26;
	int ret;

	ac107 = devm_kzalloc(dev, sizeof(*ac107), GFP_KERNEL);
	if (!ac107)
		return -ENOMEM;
	i2c_set_clientdata(i2c, ac107);
	ac107->supplies[0].supply = "dvcc";
	ac107->supplies[1].supply = "avcc";
	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(ac107->supplies), ac107->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "failed to get supplies\n");
	ac107->reset = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(ac107->reset))
		return dev_err_probe(dev, PTR_ERR(ac107->reset), "failed to get reset\n");
	ret = regulator_bulk_enable(ARRAY_SIZE(ac107->supplies), ac107->supplies);
	if (ret)
		return ret;
	ac107->powered = true;
	ret = devm_add_action_or_reset(dev, ac107_power_off, ac107);
	if (ret)
		return ret;
	gpiod_set_value_cansleep(ac107->reset, 0);
	msleep(20);
	ac107->regmap = devm_regmap_init_i2c(i2c, &ac107_regmap_config);
	if (IS_ERR(ac107->regmap))
		return PTR_ERR(ac107->regmap);
	ret = regmap_read(ac107->regmap, CHIP_AUDIO_RST, &chipid);
	if (ret)
		return dev_err_probe(dev, ret, "cannot read chip ID\n");
	if (chipid != 0x4b)
		return dev_err_probe(dev, -ENODEV, "unexpected chip ID %#x\n", chipid);
	ret = regmap_write(ac107->regmap, CHIP_AUDIO_RST, 0x12);
	if (ret)
		return ret;
	msleep(5);
	device_property_read_u32(dev, "ch1-pga-gain", &gain);
	if (gain > 31)
		return -EINVAL;
	ret = regmap_write(ac107->regmap, ANA_ADC1_CTRL3, gain);
	if (ret)
		return ret;
	gain = 26;
	device_property_read_u32(dev, "ch2-pga-gain", &gain);
	if (gain > 31)
		return -EINVAL;
	ret = regmap_write(ac107->regmap, ANA_ADC2_CTRL3, gain);
	if (ret)
		return ret;
	ret = regmap_write(ac107->regmap, ADC1_DVOL_CTRL, 0xc0);
	if (ret)
		return ret;
	ret = regmap_write(ac107->regmap, ADC2_DVOL_CTRL, 0xc0);
	if (ret)
		return ret;
	/*
	 * Sogou E1 wires AC107 SDOUT directly into RK3308 PDM_SDI3 (channels 6-7
	 * of the 8-channel PDM mic array) clocked from PDM_CLK (2.048 MHz @ 16 kHz).
	 * Enable AC107 PDM output mode with PLL 2.048 MHz -> 12.288 MHz (N=240)
	 * so all 8 microphones (6 PDM + 2 top directional AC107) capture coherently.
	 */
	{
		static const struct reg_sequence pdm_init[] = {
			{ PWR_CTRL1, 0x80 },       /* VREF enable */
			{ PWR_CTRL2, 0x55 },       /* MICBIAS1 + MICBIAS2 enable */
			{ PLL_CTRL1, 0x4b },       /* PLL_COM_EN | PLL_EN */
			{ PLL_CTRL2, 0x00 },       /* M1=0, M2=0 */
			{ PLL_CTRL3, 0x00 },       /* N MSB = 0 */
			{ PLL_CTRL4, 0xf0 },       /* N LSB = 240 (2.048MHz -> 12.288MHz) */
			{ PLL_CTRL5, 0x33 },       /* K2=1, K1=19 */
			{ PLL_CTRL6, 0x0f },
			{ PLL_CTRL7, 0xd0 },
			{ PLL_LOCK_CTRL, 0x01 },
			{ SYSCLK_CTRL, 0xa9 },     /* PLLCLK_EN | PDMCLK | SYSCLK=PLL | EN */
			{ MOD_CLK_EN, 0x07 },      /* I2S + ADC_DIG + ADC_ANA */
			{ MOD_RST_CTRL, 0x03 },
			{ I2S_CTRL, 0x15 },        /* SDO_EN | TXEN | GEN */
			{ I2S_FMT_CTRL3, 0x61 },   /* TX_PDM=1 */
			{ PDM_CTRL, 0x01 },        /* PDM_EN=1 (output on SDOUT/PDM_SDI3) */
			{ ADC_SPRC, 0x03 },        /* 16 kHz */
			{ ADC_DIG_EN, 0x07 },      /* global + ADC1 + ADC2 */
			{ HPF_EN, 0x03 },
			{ ADC1_DVOL_CTRL, 0xc8 },
			{ ADC2_DVOL_CTRL, 0xc8 },
			{ ANA_ADC1_CTRL3, 0x1f },  /* 31 dB PGA */
			{ ANA_ADC2_CTRL3, 0x1f },  /* 31 dB PGA */
			{ ANA_ADC1_CTRL5, 0x40 },  /* RX1_GLOBAL_EN */
			{ ANA_ADC2_CTRL5, 0x40 },  /* RX2_GLOBAL_EN */
		};
		ret = regmap_multi_reg_write(ac107->regmap, pdm_init, ARRAY_SIZE(pdm_init));
		if (ret)
			return ret;
		dev_info(dev, "AC107 initialized in PDM capture mode (PDM_SDI3 ch6-7, 2.048MHz PLL)\n");
	}
	return devm_snd_soc_register_component(dev, &ac107_component, &ac107_dai, 1);
}

static const struct of_device_id ac107_of_match[] = {
	{ .compatible = "allwinner,sunxi-ac107" },
	{ .compatible = "ac107" },
	{ }
};
MODULE_DEVICE_TABLE(of, ac107_of_match);

static const struct i2c_device_id ac107_i2c_ids[] = {
	{ "ac107", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, ac107_i2c_ids);

static struct i2c_driver ac107_i2c_driver = {
	.driver = {
		.name = "ac107",
		.of_match_table = ac107_of_match,
	},
	.probe = ac107_i2c_probe,
	.id_table = ac107_i2c_ids,
};
module_i2c_driver(ac107_i2c_driver);

MODULE_DESCRIPTION("AC107 two-channel microphone ADC");
MODULE_AUTHOR("panjunwen; Sogou E1 Linux 6.12 port");
MODULE_LICENSE("GPL");
