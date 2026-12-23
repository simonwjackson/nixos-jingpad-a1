// SPDX-License-Identifier: GPL-2.0-only
/* SC2730 capture path for the stage mic test: the two built-in analog
 * microphones (MICBIAS1 -> "MIC Pin" -> ADCL, MICBIAS2 -> "MIC2 Pin" ->
 * ADCR) through the ADC PGAs and ADCs to the codec digital ADC. Port of
 * UBports e81d25a48 sound/soc/sprd/codec/sprd/sc2730/{sprd-codec.c,
 * sprd-audio-power.c,sprd-codec.h,aud_topa_rf.h}, in the register
 * numbering of the Stage B port (roc1-sc2730-codec.c): digital 0x1000-
 * 0x108f (AGCP MMIO), TOPA 0x1100-0x1157 and analog 0x2000-0x228f (PMIC
 * ADI, minus 0x1000).
 *
 * Fixed route from vendor audio_route.xml <double-mic> (both built-in mics,
 * "MIC Boost"/"AUXMIC Boost" have no kernel control and are ignored by the
 * vendor too) and <only_codec_c>: ADC LRCLK and ADC1 LRCLK invert,
 * MainMIC->ADCL, AuxMIC->ADCR, both "Mic Function"s on. ADC PGA gain raw
 * 0x07 on both sides: vendor audio_params/sprd/codec.xml Music/Handsfree/
 * Record mode 40. No mixer, gain or mute control is exposed. The DAC, the
 * charge pump and the HP and receiver drivers are never powered here.
 *
 * Deviations: the AD mixer switches (ANA_CDC1) are PGA widgets, so they are
 * set with the path and cleared after it, not left set by a control; the
 * DAC-only writes of sprd_codec_digital_open (DAC mute, SDM) are left out.
 */
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/regmap.h>
#include <sound/soc.h>
#include <sound/soc-dapm.h>
#include "roc1-mic.h"

/* digital (AUD_*) */
#define AUD_TOP_CTL		0x1000
#define AUD_I2S_CTL		0x1008
#define AUD_DAC_CTL		0x100c
#define AUD_ADC_CTL		0x1018
#define AUD_DMIC_CTL		0x1030
#define AUD_ADC1_I2S_CTL	0x1034
#define AUD_DNS_AUTOGATE_EN	0x1084
#define AUD_DNS_SW		0x1088
#define DIG_END			0x1090
/* TOPA (AUD_CFGA_*) */
#define CFGA_CLK_EN		0x1100
#define CFGA_SOFT_RST		0x1104
#define CFGA_LP_MODULE_CTRL	0x1108
#define CFGA_ANA_ET2		0x1110
#define CFGA_AUDIF_CTL0		0x1140
/* analog (ANA_*) */
#define ANA_PMU0		0x2000
#define ANA_PMU1		0x2004
#define ANA_PMU5		0x2014
#define ANA_CLK0		0x2068
#define ANA_CDC0		0x2074
#define ANA_CDC1		0x2078
#define ANA_CDC2		0x207c
#define ANA_CDC3		0x2080
#define ANA_CDC5		0x2088
#define ANA_CDC10		0x209c
#define ANA_CDC14		0x20ac
#define ANA_DCL0		0x20fc
#define ANA_DCL1		0x2100
#define ANA_DCL7		0x2118
#define ANA_DCL9		0x2120
#define ANA_END			0x2290
/* PMIC globals, raw ADI addresses */
#define GLB_ARM_MODULE_EN	0x1808
#define GLB_ARM_CLK_EN		0x180c
#define GLB_XTL_WAIT_CTRL	0x1b78
#define GLB_AUDIO_CTRL0		0x1b94
/* AGCP AHB */
#define AGCP_MODULE_EB0		0x00
#define AGCP_AUD_EB		BIT(19)
#define AGCP_AUDIF_CKG_AUTO_EN	BIT(20)

/* ANA_PMU0 */
#define VB_EN			BIT(13)
#define VB_SLEEP_EN		BIT(10)
#define BG_EN			BIT(9)
#define BIAS_EN			BIT(4)
#define CP_EN			BIT(3)
#define CP_AD_EN		BIT(2)
#define CP_LDO_EN		BIT(1)
/* ANA_PMU1 */
#define MIC2_BIAS_EN		BIT(1)
#define MIC1_BIAS_EN		BIT(0)
/* ANA_CLK0 */
#define ANA_CLK_EN		BIT(15)
#define CLK_DCL_32K_EN		BIT(13)
#define CLK_DCL_6M5_EN		BIT(12)
#define CLK_DIG_6M5_EN		BIT(11)
#define CLK_ADC_EN		BIT(9)
#define CLK_DAC_EN		BIT(8)
#define CLK_CP_EN		BIT(7)
/* ANA_CDC0 */
#define PGA_ADC_IBIAS_EN	BIT(11)
#define PGA_ADC_VCM_VREF_BUF_EN	BIT(10)
#define ADPGAL_EN		BIT(9)
#define ADPGAR_EN		BIT(8)
#define ADL_EN			BIT(7)
#define ADR_EN			BIT(6)
#define ADL_CLK_EN		BIT(5)
#define ADR_CLK_EN		BIT(4)
#define ADL_RST			BIT(3)
#define ADR_RST			BIT(2)
#define ADL_CLK_RST		BIT(1)
#define ADR_CLK_RST		BIT(0)
#define CDC0_ON			GENMASK(11, 4)
#define CDC0_RST		GENMASK(3, 0)
/* ANA_CDC1: AD mixer inputs */
#define SVSNSADL		BIT(5)
#define SISNSADR		BIT(4)
#define SHMICPGAL		BIT(3)
#define SHMICPGAR		BIT(2)
#define SMIC1PGAL		BIT(1)
#define SMIC2PGAR		BIT(0)
#define CDC1_ALL		GENMASK(5, 0)
/* ANA_CDC2 */
#define ADPGAL_G		GENMASK(5, 3)
#define ADPGAR_G		GENMASK(2, 0)
#define ADPGA_RAW		0x07
#define ADPGA_GAINS		(FIELD_PREP_CONST(ADPGAL_G, ADPGA_RAW) | \
				 FIELD_PREP_CONST(ADPGAR_G, ADPGA_RAW))
/* ANA_CDC5 / 10 / 14: playback path, must stay off */
#define DAL_EN			BIT(4)
#define DAR_EN			BIT(3)
#define HPL_EN			BIT(3)
#define HPR_EN			BIT(2)
#define HPBUF_EN		BIT(1)
#define RCV_EN			BIT(0)
#define PA_EN			BIT(6)
#define PA_D_EN			BIT(5)
/* ANA_DCL0 / ANA_DCL1 */
#define RSTN_AUD_DCL_32K	BIT(15)
#define RSTN_AUD_DIG_DRV_SOFT	BIT(10)
#define RSTN_AUD_HPDPOP		BIT(9)
#define RSTN_AUD_DIG_DCL	BIT(0)
#define RSTN_AUD_DIG_INTC	BIT(10)
#define DCL_EN			BIT(9)
#define DIG_CLK_INTC_EN		BIT(8)
#define DIG_CLK_DRV_SOFT_EN	BIT(1)
/* digital bits */
#define DAC_EN_L		BIT(0)
#define ADC_EN_L		BIT(1)
#define DAC_EN_R		BIT(2)
#define ADC_EN_R		BIT(3)
#define ADC_SINC_SEL		GENMASK(9, 8)	/* 0: ADC (not DAC loop, not DMIC) */
#define ADC1_EN_L		BIT(10)
#define ADC1_EN_R		BIT(11)
#define ADC1_SINC_SEL		GENMASK(15, 14)
#define ADC_ALL_EN		(ADC_EN_L | ADC_EN_R | ADC1_EN_L | ADC1_EN_R)
#define ADC_LR_SEL		BIT(2)
#define ADC1_LR_SEL		BIT(0)
#define ADC_SRC_N		GENMASK(3, 0)
#define ADC1_SRC_N		GENMASK(7, 4)
#define ADC_RATE_48000		(48000 / 4000)	/* sprd_codec_set_ad_sample_rate */
#define ADC_RATES		(FIELD_PREP_CONST(ADC_SRC_N, ADC_RATE_48000) | \
				 FIELD_PREP_CONST(ADC1_SRC_N, ADC_RATE_48000))
#define DMIC_EN			(BIT(7) | BIT(6))	/* ADC1_DMIC1_EN, ADC_DMIC_EN */
#define LP_DAC_EN_L		BIT(2)
#define LP_ADC_EN_L		BIT(3)
#define LP_DAC_EN_R		BIT(4)
#define LP_ADC_EN_R		BIT(5)

struct sc2730_adc {
	struct device *dev;
	struct roc1_sc2730_cfg cfg;
	struct mutex dig_lock;
	unsigned int dig_count;
};

static void wait_ms(unsigned int ms)
{
	if (ms < 20)
		usleep_range(ms * 1000, ms * 1000 + 200);
	else
		msleep(ms);
}

/* codec_digital_reg_enable/disable: AUD_EB around every digital access. */
static int dig_get(struct sc2730_adc *c)
{
	int ret = 0;

	mutex_lock(&c->dig_lock);
	if (!c->dig_count++) {
		ret = regmap_update_bits(c->cfg.agcp, AGCP_MODULE_EB0, AGCP_AUD_EB, AGCP_AUD_EB);
		if (!ret)
			ret = regmap_update_bits(c->cfg.agcp, AGCP_MODULE_EB0,
						 AGCP_AUDIF_CKG_AUTO_EN, AGCP_AUDIF_CKG_AUTO_EN);
		if (ret)
			c->dig_count--;
	}
	mutex_unlock(&c->dig_lock);
	return ret;
}

static void dig_put(struct sc2730_adc *c)
{
	mutex_lock(&c->dig_lock);
	if (c->dig_count && !--c->dig_count) {
		regmap_update_bits(c->cfg.agcp, AGCP_MODULE_EB0, AGCP_AUDIF_CKG_AUTO_EN, 0);
		regmap_update_bits(c->cfg.agcp, AGCP_MODULE_EB0, AGCP_AUD_EB, 0);
	}
	mutex_unlock(&c->dig_lock);
}

static unsigned int codec_read(struct snd_soc_component *comp, unsigned int reg)
{
	struct sc2730_adc *c = snd_soc_component_get_drvdata(comp);
	unsigned int val = 0;

	if (reg >= AUD_TOP_CTL && reg < DIG_END && IS_ALIGNED(reg, 4)) {
		if (dig_get(c))
			return 0;
		val = readl(c->cfg.dig + reg - AUD_TOP_CTL);
		dig_put(c);
	} else if (reg >= CFGA_CLK_EN && reg < ANA_END && IS_ALIGNED(reg, 4)) {
		if (regmap_read(c->cfg.adi, reg - 0x1000, &val))
			val = 0;
	}
	return val;
}

static int codec_write(struct snd_soc_component *comp, unsigned int reg, unsigned int val)
{
	struct sc2730_adc *c = snd_soc_component_get_drvdata(comp);
	int ret;

	if (reg >= AUD_TOP_CTL && reg < DIG_END && IS_ALIGNED(reg, 4)) {
		ret = dig_get(c);
		if (ret)
			return ret;
		writel(val, c->cfg.dig + reg - AUD_TOP_CTL);
		dig_put(c);
		return 0;
	}
	if (reg >= CFGA_CLK_EN && reg < ANA_END && IS_ALIGNED(reg, 4))
		return regmap_write(c->cfg.adi, reg - 0x1000, val);
	return -EINVAL;
}

static int upd(struct snd_soc_component *comp, unsigned int reg, unsigned int mask,
	       unsigned int val)
{
	int ret = snd_soc_component_update_bits(comp, reg, mask, val);

	return ret < 0 ? ret : 0;
}

static int upd_checked(struct snd_soc_component *comp, unsigned int reg, unsigned int mask,
		       unsigned int val)
{
	int ret = upd(comp, reg, mask, val);

	if (ret)
		return ret;
	return (snd_soc_component_read(comp, reg) & mask) == val ? 0 : -EIO;
}

static struct sc2730_adc *w_codec(struct snd_soc_dapm_widget *w, struct snd_soc_component **comp)
{
	*comp = snd_soc_dapm_to_component(w->dapm);
	return snd_soc_component_get_drvdata(*comp);
}

/* vreg_enable/vreg_disable. The analog soft reset of the first enable
 * already ran in roc1_sc2730_cp_short_check, as in Stage B.
 */
static int vreg_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;
	struct sc2730_adc *c = w_codec(w, &comp);

	return regmap_update_bits(c->cfg.adi, GLB_ARM_MODULE_EN, BIT(4),
				  SND_SOC_DAPM_EVENT_ON(event) ? BIT(4) : 0);
}

/* sprd_codec_power_enable/disable plus the fixed ADC PGA gains. */
static int analog_power_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;
	struct sc2730_adc *c = w_codec(w, &comp);
	struct regmap *adi = c->cfg.adi;
	u32 clk = BIT(7) | BIT(1) | BIT(0), rst = BIT(2) | BIT(1);
	bool on = SND_SOC_DAPM_EVENT_ON(event);
	int ret;

	ret = regmap_update_bits(adi, GLB_ARM_CLK_EN, clk, on ? clk : 0) ?:
	      regmap_update_bits(adi, GLB_AUDIO_CTRL0, BIT(1), on ? BIT(1) : 0);
	if (!ret && on)
		ret = regmap_update_bits(adi, GLB_XTL_WAIT_CTRL, BIT(8), BIT(8));
	/* sprd_codec_audif_clk_enable */
	ret = ret ?: upd(comp, CFGA_CLK_EN, BIT(1), on ? BIT(1) : 0);
	ret = ret ?: upd(comp, CFGA_SOFT_RST, rst, rst);
	udelay(10);
	ret = ret ?: upd(comp, CFGA_SOFT_RST, rst, 0);
	ret = ret ?: upd(comp, CFGA_AUDIF_CTL0, BIT(4), 0);
	ret = ret ?: upd(comp, CFGA_ANA_ET2, BIT(8), on ? BIT(8) : 0);
	/* VB regulator mode: NORMAL on, STANDBY off */
	ret = ret ?: upd(comp, ANA_PMU0, VB_SLEEP_EN, on ? 0 : VB_SLEEP_EN);
	if (ret || !on)
		return ret;
	return upd_checked(comp, ANA_CDC2, ADPGAL_G | ADPGAR_G, ADPGA_GAINS);
}

/* digital_power_event / sprd_codec_digital_open for the ADC side. */
static int digital_power_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;
	struct sc2730_adc *c = w_codec(w, &comp);
	int ret;

	if (SND_SOC_DAPM_EVENT_OFF(event)) {
		dig_put(c);
		return 0;
	}
	ret = dig_get(c);
	if (ret)
		return ret;
	/* sprd_codec_sample_rate_setting: AD and AD1 at the fixed 48000 */
	ret = upd(comp, AUD_ADC_CTL, ADC_SRC_N | ADC1_SRC_N, ADC_RATES);
	/* ADC LRCLK Select / ADC1 LRCLK Select = invert */
	ret = ret ?: upd(comp, AUD_I2S_CTL, ADC_LR_SEL, ADC_LR_SEL);
	ret = ret ?: upd(comp, AUD_ADC1_I2S_CTL, ADC1_LR_SEL, ADC1_LR_SEL);
	/* "Digital ADC In Sel" and "Digital ADC1 In Sel" = ADC */
	ret = ret ?: upd(comp, AUD_TOP_CTL, ADC_SINC_SEL | ADC1_SINC_SEL, 0);
	ret = ret ?: upd(comp, AUD_DNS_AUTOGATE_EN, 0xffff, 0x3303);
	ret = ret ?: upd(comp, AUD_DNS_SW, BIT(0), 0);
	if (ret)
		dig_put(c);
	return ret;
}

static int audio_dcl_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;
	u32 rstn = RSTN_AUD_DCL_32K | RSTN_AUD_DIG_DRV_SOFT | RSTN_AUD_HPDPOP | RSTN_AUD_DIG_DCL;
	int ret;

	w_codec(w, &comp);
	ret = upd(comp, ANA_DCL9, GENMASK(2, 0), 0) ?:
	      upd(comp, ANA_DCL7, GENMASK(15, 13), BIT(13)) ?:
	      upd(comp, ANA_DCL0, rstn, rstn) ?:
	      upd(comp, ANA_DCL1, RSTN_AUD_DIG_INTC, RSTN_AUD_DIG_INTC);
	udelay(200);
	return ret;
}

/* adcl_event / adcr_event: clock reset pulse, ADx_RST 0-1-0 (the 1 state
 * at least 20 cycles of 6.5 MHz), then 60 ms for the vendor's ~70 ms pop.
 */
static int adc_side_event(struct snd_soc_component *comp, u32 clk_rst, u32 rst, int event)
{
	int ret;

	if (event == SND_SOC_DAPM_PRE_PMU) {
		ret = upd(comp, ANA_CDC0, clk_rst, clk_rst) ?:
		      upd(comp, ANA_CDC0, clk_rst, 0) ?:
		      upd(comp, ANA_CDC0, rst, 0);
		udelay(4);
		ret = ret ?: upd(comp, ANA_CDC0, rst, rst);
		udelay(4);
		return ret;
	}
	ret = upd(comp, ANA_CDC0, rst, 0);
	wait_ms(60);
	return ret;
}

static int adcl_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;

	w_codec(w, &comp);
	return adc_side_event(comp, ADL_CLK_RST, ADL_RST, event);
}

static int adcr_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;

	w_codec(w, &comp);
	return adc_side_event(comp, ADR_CLK_RST, ADR_RST, event);
}

static const struct snd_soc_dapm_widget widgets[] = {
	/* vendor regulators, parents first */
	SND_SOC_DAPM_SUPPLY_S("VREG", -7, SND_SOC_NOPM, 0, 0, vreg_event,
			      SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_SUPPLY_S("VB", -6, ANA_PMU0, 13, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("BG", -5, ANA_PMU0, 9, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("BIAS", -5, ANA_PMU0, 4, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("DCL", -4, ANA_DCL1, 9, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("DIG_CLK_INTC", -3, ANA_DCL1, 8, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("CLK_DCL_32K", -3, ANA_CLK0, 13, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("MICBIAS1", -2, ANA_PMU1, 0, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("MICBIAS2", -2, ANA_PMU1, 1, 0, NULL, 0),
	/* vendor supplies */
	SND_SOC_DAPM_SUPPLY_S("Analog Power", 0, SND_SOC_NOPM, 0, 0, analog_power_event,
			      SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_SUPPLY_S("Digital Power", 1, SND_SOC_NOPM, 0, 0, digital_power_event,
			      SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_SUPPLY_S("ANA_CLK", 1, ANA_CLK0, 15, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("CLK_DCL_6M5", 1, ANA_CLK0, 12, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("CLK_ADC", 1, ANA_CLK0, 9, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("CLK_DIG_6M5", 1, ANA_CLK0, 11, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("DIG_CLK_DRV_SOFT", 5, ANA_DCL1, 1, 0, audio_dcl_event,
			      SND_SOC_DAPM_POST_PMU),
	SND_SOC_DAPM_SUPPLY_S("ADCL_CLK", 5, ANA_CDC0, 5, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("ADCR_CLK", 5, ANA_CDC0, 4, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("ADC_IBIAS", 3, ANA_CDC0, 11, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("ADC_VREF_BUF", 3, ANA_CDC0, 10, 0, NULL, 0),
	/* AD route */
	SND_SOC_DAPM_INPUT("MIC Pin"),
	SND_SOC_DAPM_INPUT("MIC2 Pin"),
	SND_SOC_DAPM_PGA_S("MainMICADCL", -1, ANA_CDC1, 1, 0, NULL, 0),
	SND_SOC_DAPM_PGA_S("AuxMICADCR", -1, ANA_CDC1, 0, 0, NULL, 0),
	SND_SOC_DAPM_PGA("ADCL Gain", ANA_CDC0, 9, 0, NULL, 0),
	SND_SOC_DAPM_PGA("ADCR Gain", ANA_CDC0, 8, 0, NULL, 0),
	SND_SOC_DAPM_PGA_E("ADCL Switch", ANA_CDC0, 7, 0, NULL, 0, adcl_event,
			   SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMU),
	SND_SOC_DAPM_PGA_E("ADCR Switch", ANA_CDC0, 6, 0, NULL, 0, adcr_event,
			   SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMU),
	SND_SOC_DAPM_PGA_S("ADie Digital ADCL Switch", 2, CFGA_LP_MODULE_CTRL, 3, 0, NULL, 0),
	SND_SOC_DAPM_PGA_S("ADie Digital ADCR Switch", 2, CFGA_LP_MODULE_CTRL, 5, 0, NULL, 0),
	SND_SOC_DAPM_PGA_S("Digital ADCL Switch", 4, AUD_TOP_CTL, 1, 0, NULL, 0),
	SND_SOC_DAPM_PGA_S("Digital ADCR Switch", 4, AUD_TOP_CTL, 3, 0, NULL, 0),
	SND_SOC_DAPM_PGA_S("Digital ADC1L Switch", 4, AUD_TOP_CTL, 10, 0, NULL, 0),
	SND_SOC_DAPM_PGA_S("Digital ADC1R Switch", 4, AUD_TOP_CTL, 11, 0, NULL, 0),
	SND_SOC_DAPM_ADC("ADC", ROC1_MIC_STREAM, SND_SOC_NOPM, 0, 0),
};

/* vendor sprd_codec_intercon restricted to MIC/MIC2 -> ADC. The "Digital
 * ADC In Sel" muxes are fixed at "ADC" and the AUD ADCx virtual switches
 * are on, so their legs are plain routes; the vendor powers ADC1 with ADC.
 */
static const struct snd_soc_dapm_route routes[] = {
	{"VB", NULL, "VREG"},
	{"BG", NULL, "VB"}, {"BIAS", NULL, "VB"}, {"DCL", NULL, "VB"},
	{"DIG_CLK_INTC", NULL, "DCL"}, {"CLK_DCL_32K", NULL, "DCL"},
	{"MICBIAS1", NULL, "BIAS"}, {"MICBIAS2", NULL, "BIAS"},
	{"Analog Power", NULL, "BIAS"},
	{"ANA_CLK", NULL, "Analog Power"},
	{"CLK_DCL_32K", NULL, "ANA_CLK"},
	{"CLK_DCL_6M5", NULL, "CLK_DCL_32K"},
	{"CLK_DIG_6M5", NULL, "CLK_DCL_6M5"},
	{"ADC_IBIAS", NULL, "ADC_VREF_BUF"},
	{"CLK_ADC", NULL, "CLK_DIG_6M5"},
	{"CLK_ADC", NULL, "DCL"},
	{"CLK_ADC", NULL, "DIG_CLK_DRV_SOFT"},
	{"CLK_ADC", NULL, "Digital Power"},
	{"CLK_ADC", NULL, "ADC_IBIAS"},
	/* Deviation. In the vendor DIG_CLK_INTC feeds only DIG_CLK_HPDPOP; its
	 * owner is sprd_headset_regulator_init (sprd-headset-sc2730.c), which
	 * turns it on at boot and never off (ANA_DCL1 0x0700 on the vendor kernel). Mainline
	 * has no headset driver, so the bit came in from the vendor kernel
	 * across the kexec, unowned: on at START (0702), still on after close
	 * (0500, a test run). This leg gives it to the capture path: on with the
	 * ADC clock, as in the vendor's running state, and off when DAPM
	 * powers the path down, so the idle check can stay strict.
	 */
	{"CLK_ADC", NULL, "DIG_CLK_INTC"},
	{"MICBIAS1", NULL, "BG"},
	{"MICBIAS2", NULL, "BG"},
	{"MIC Pin", NULL, "MICBIAS1"},
	{"MIC2 Pin", NULL, "MICBIAS2"},
	{"MainMICADCL", NULL, "MIC Pin"},
	{"AuxMICADCR", NULL, "MIC2 Pin"},
	{"ADCL Gain", NULL, "MainMICADCL"},
	{"ADCR Gain", NULL, "AuxMICADCR"},
	{"ADCL Switch", NULL, "ADCL_CLK"},
	{"ADCR Switch", NULL, "ADCR_CLK"},
	{"ADCL Switch", NULL, "ADCL Gain"},
	{"ADCR Switch", NULL, "ADCR Gain"},
	{"ADie Digital ADCL Switch", NULL, "ADCL Switch"},
	{"ADie Digital ADCR Switch", NULL, "ADCR Switch"},
	{"Digital ADCL Switch", NULL, "ADie Digital ADCL Switch"},
	{"Digital ADCL Switch", NULL, "ADie Digital ADCR Switch"},
	{"Digital ADCR Switch", NULL, "ADie Digital ADCL Switch"},
	{"Digital ADCR Switch", NULL, "ADie Digital ADCR Switch"},
	{"Digital ADC1L Switch", NULL, "ADie Digital ADCL Switch"},
	{"Digital ADC1L Switch", NULL, "ADie Digital ADCR Switch"},
	{"Digital ADC1R Switch", NULL, "ADie Digital ADCL Switch"},
	{"Digital ADC1R Switch", NULL, "ADie Digital ADCR Switch"},
	{"ADC", NULL, "Digital ADCL Switch"},
	{"ADC", NULL, "Digital ADCR Switch"},
	{"ADC", NULL, "Digital ADC1L Switch"},
	{"ADC", NULL, "Digital ADC1R Switch"},
	{"ADC", NULL, "CLK_ADC"},
};

struct expect {
	unsigned int reg, mask, val;
	const char *name;
};

/* The powered capture route at START. A zero mask is logged only. */
static const struct expect running[] = {
	{ ANA_PMU0, VB_EN | VB_SLEEP_EN | BG_EN | BIAS_EN | CP_EN | CP_AD_EN | CP_LDO_EN,
	  VB_EN | BG_EN | BIAS_EN, "ANA_PMU0" },
	{ ANA_PMU1, MIC1_BIAS_EN | MIC2_BIAS_EN, MIC1_BIAS_EN | MIC2_BIAS_EN, "ANA_PMU1" },
	{ ANA_PMU5, 0, 0, "ANA_PMU5" },		/* MIC bias voltages: record only */
	{ ANA_CLK0, ANA_CLK_EN | CLK_DCL_32K_EN | CLK_DCL_6M5_EN | CLK_DIG_6M5_EN | CLK_ADC_EN |
		    CLK_DAC_EN | CLK_CP_EN,
	  ANA_CLK_EN | CLK_DCL_32K_EN | CLK_DCL_6M5_EN | CLK_DIG_6M5_EN | CLK_ADC_EN, "ANA_CLK0" },
	{ ANA_DCL1, DCL_EN | DIG_CLK_INTC_EN | DIG_CLK_DRV_SOFT_EN,
	  DCL_EN | DIG_CLK_INTC_EN | DIG_CLK_DRV_SOFT_EN, "ANA_DCL1" },
	{ ANA_CDC0, CDC0_ON | CDC0_RST, CDC0_ON, "ANA_CDC0" },
	{ ANA_CDC1, CDC1_ALL, SMIC1PGAL | SMIC2PGAR, "ANA_CDC1" },
	{ ANA_CDC2, ADPGAL_G | ADPGAR_G, ADPGA_GAINS, "ANA_CDC2" },
	{ ANA_CDC3, 0, 0, "ANA_CDC3" },		/* PGA bias/VCM/bypass: record only */
	{ ANA_CDC5, DAL_EN | DAR_EN, 0, "ANA_CDC5" },
	{ ANA_CDC10, HPL_EN | HPR_EN | HPBUF_EN | RCV_EN, 0, "ANA_CDC10" },
	{ ANA_CDC14, PA_EN | PA_D_EN, 0, "ANA_CDC14" },
	{ AUD_TOP_CTL, DAC_EN_L | DAC_EN_R | ADC_ALL_EN | ADC_SINC_SEL | ADC1_SINC_SEL,
	  ADC_ALL_EN, "AUD_TOP_CTL" },
	{ AUD_I2S_CTL, ADC_LR_SEL, ADC_LR_SEL, "AUD_I2S_CTL" },
	{ AUD_ADC1_I2S_CTL, ADC1_LR_SEL, ADC1_LR_SEL, "AUD_ADC1_I2S_CTL" },
	{ AUD_ADC_CTL, ADC_SRC_N | ADC1_SRC_N, ADC_RATES, "AUD_ADC_CTL" },
	{ AUD_DMIC_CTL, DMIC_EN, 0, "AUD_DMIC_CTL" },
	{ AUD_DAC_CTL, 0, 0, "AUD_DAC_CTL" },	/* not written here: record only */
	{ CFGA_LP_MODULE_CTRL, LP_DAC_EN_L | LP_DAC_EN_R | LP_ADC_EN_L | LP_ADC_EN_R,
	  LP_ADC_EN_L | LP_ADC_EN_R, "LP_MODULE" },
};

/* After close every capture-path enable is off; the playback path was never on. */
static const struct expect idle[] = {
	{ ANA_PMU0, VB_EN | BG_EN | BIAS_EN | CP_EN | CP_AD_EN | CP_LDO_EN, 0, "ANA_PMU0" },
	{ ANA_PMU1, MIC1_BIAS_EN | MIC2_BIAS_EN, 0, "ANA_PMU1" },
	{ ANA_CLK0, ANA_CLK_EN | CLK_DCL_32K_EN | CLK_DCL_6M5_EN | CLK_DIG_6M5_EN | CLK_ADC_EN |
		    CLK_DAC_EN | CLK_CP_EN, 0, "ANA_CLK0" },
	{ ANA_DCL1, DCL_EN | DIG_CLK_INTC_EN | DIG_CLK_DRV_SOFT_EN, 0, "ANA_DCL1" },
	{ ANA_CDC0, CDC0_ON, 0, "ANA_CDC0" },
	{ ANA_CDC1, CDC1_ALL, 0, "ANA_CDC1" },
	{ ANA_CDC5, DAL_EN | DAR_EN, 0, "ANA_CDC5" },
	{ ANA_CDC10, HPL_EN | HPR_EN | HPBUF_EN | RCV_EN, 0, "ANA_CDC10" },
	{ ANA_CDC14, PA_EN | PA_D_EN, 0, "ANA_CDC14" },
	{ AUD_TOP_CTL, DAC_EN_L | DAC_EN_R | ADC_ALL_EN, 0, "AUD_TOP_CTL" },
	{ CFGA_LP_MODULE_CTRL, LP_DAC_EN_L | LP_DAC_EN_R | LP_ADC_EN_L | LP_ADC_EN_R, 0, "LP_MODULE" },
};

static int check(struct snd_soc_component *comp, const struct expect *e, int n,
		 const char *what)
{
	struct sc2730_adc *c = snd_soc_component_get_drvdata(comp);
	unsigned int val;
	int i, bad = 0;

	for (i = 0; i < n; i++) {
		val = snd_soc_component_read(comp, e[i].reg);
		dev_info(c->dev, "%s %s=%04x\n", what, e[i].name, val);
		if ((val & e[i].mask) != e[i].val) {
			dev_err(c->dev, "%s %s mask %04x want %04x\n", what, e[i].name,
				e[i].mask, e[i].val);
			bad++;
		}
	}
	return bad ? -EIO : 0;
}

/* sprd_codec_pcm_hw_params, capture: AD and AD1 at the fixed 48000. */
static int dai_hw_params(struct snd_pcm_substream *s, struct snd_pcm_hw_params *p,
			 struct snd_soc_dai *dai)
{
	if (s->stream != SNDRV_PCM_STREAM_CAPTURE || params_rate(p) != 48000)
		return -EINVAL;
	return upd(dai->component, AUD_ADC_CTL, ADC_SRC_N | ADC1_SRC_N, ADC_RATES);
}

static const struct snd_soc_dai_ops dai_ops = {
	.hw_params = dai_hw_params,
};

static struct snd_soc_dai_driver dai_drv = {
	.name = ROC1_MIC_CODEC_DAI,
	.capture = {
		.stream_name = ROC1_MIC_STREAM,
		.channels_min = 2, .channels_max = 2,
		.rates = SNDRV_PCM_RATE_48000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE,
	},
	.ops = &dai_ops,
};

static const struct snd_soc_component_driver comp_drv = {
	.name = "roc1-sc2730-mic",
	.read = codec_read,
	.write = codec_write,
	.dapm_widgets = widgets,
	.num_dapm_widgets = ARRAY_SIZE(widgets),
	.dapm_routes = routes,
	.num_dapm_routes = ARRAY_SIZE(routes),
	.endianness = 1,
};

int roc1_sc2730_adc_register(struct device *dev, const struct roc1_sc2730_cfg *cfg)
{
	struct sc2730_adc *c;

	if (!cfg->adi || !cfg->dig || !cfg->agcp)
		return -EINVAL;
	c = devm_kzalloc(dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	c->dev = dev;
	c->cfg = *cfg;
	mutex_init(&c->dig_lock);
	dev_set_drvdata(dev, c);
	return devm_snd_soc_register_component(dev, &comp_drv, &dai_drv, 1);
}

int roc1_sc2730_adc_route_check(struct device *dev)
{
	struct sc2730_adc *c = dev_get_drvdata(dev);
	struct snd_soc_component *comp = snd_soc_lookup_component(dev, NULL);
	int ret;

	if (!c || !comp)
		return -ENODEV;
	ret = check(comp, running, ARRAY_SIZE(running), "start");
	if (!ret)
		dev_info(dev, "capture route verified; HP, receiver and PA drivers off\n");
	return ret;
}

int roc1_sc2730_adc_idle_check(struct device *dev)
{
	struct sc2730_adc *c = dev_get_drvdata(dev);
	struct snd_soc_component *comp = snd_soc_lookup_component(dev, NULL);
	int ret;

	if (!c || !comp)
		return -ENODEV;
	if (c->dig_count) {
		dev_err(dev, "digital clock still held (%u)\n", c->dig_count);
		return -EBUSY;
	}
	/* Analog reads need the register block enabled; restore it off. */
	ret = regmap_update_bits(c->cfg.adi, GLB_ARM_MODULE_EN, BIT(4), BIT(4));
	if (ret)
		return ret;
	ret = check(comp, idle, ARRAY_SIZE(idle), "idle");
	return regmap_update_bits(c->cfg.adi, GLB_ARM_MODULE_EN, BIT(4), 0) ?: ret;
}
