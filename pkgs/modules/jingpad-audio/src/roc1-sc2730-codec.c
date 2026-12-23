// SPDX-License-Identifier: GPL-2.0-only
/* SC2730 DAC -> HPL/HPR -> "HP Pin" playback path for the Stage B silence
 * test. Port of UBports e81d25a48 sound/soc/sprd/codec/sprd/sc2730/
 * {sprd-codec.c,sprd-audio-power.c,sprd-audio-sc2730.h,aud_topa_rf.h}.
 *
 * Register numbers are the vendor's, so mainline DAPM sorts and coalesces
 * widgets as the vendor did: digital 0x1000-0x108f (AGCP MMIO), TOPA
 * 0x1100-0x1157 and analog 0x2000-0x228f (PMIC ADI, minus 0x1000). The
 * vendor regulators VREG, VB, BG, BIAS, DCL, DIG_CLK_INTC and CLK_DCL_32K
 * become supplies with negative subsequences: they still power up before,
 * and down after, every other supply.
 *
 * Fixed speaker route from vendor audio_route.xml <speaker>: HP mix mode 0,
 * DAC LRCLK invert, HPL selected (not EAR), DACL->HPL and DACR->HPR. No
 * mixer, gain or mute control is exposed. Stage B requests the DAC soft
 * mute; the vendor instead clears DAC_MUTE_EN.
 */
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/regmap.h>
#include <sound/soc.h>
#include <sound/soc-dapm.h>
#include "roc1-silence.h"
#include "roc1-daily.h"

/* digital (AUD_*) */
#define AUD_TOP_CTL		0x1000
#define AUD_I2S_CTL		0x1008
#define AUD_DAC_CTL		0x100c
#define AUD_SDM_CTL0		0x1010
#define AUD_AUD_STS0		0x1020
#define AUD_DAC_SDM_L		0x1038
#define AUD_DAC_SDM_H		0x103c
#define AUD_DNS_AUTOGATE_EN	0x1084
#define AUD_DNS_SW		0x1088
#define DIG_END			0x1090
/* TOPA (AUD_CFGA_*) */
#define CFGA_CLK_EN		0x1100
#define CFGA_SOFT_RST		0x1104
#define CFGA_LP_MODULE_CTRL	0x1108
#define CFGA_ANA_ET1		0x110c
#define CFGA_ANA_ET2		0x1110
#define CFGA_AUDIF_CTL0		0x1140
/* analog (ANA_*) */
#define ANA_PMU0		0x2000
#define ANA_PMU7		0x201c
#define ANA_PMU8		0x2020
#define ANA_CLK0		0x2068
#define ANA_CDC5		0x2088
#define ANA_CDC7		0x2090
#define ANA_CDC9		0x2098
#define ANA_CDC10		0x209c
#define ANA_CDC11		0x20a0
#define ANA_CDC13		0x20a8
#define ANA_CDC14		0x20ac
#define ANA_DCL0		0x20fc
#define ANA_DCL1		0x2100
#define ANA_DCL5		0x2110
#define ANA_DCL7		0x2118
#define ANA_DCL9		0x2120
#define ANA_DCL10		0x2124
#define ANA_DCL11		0x2128
#define ANA_DCL14		0x2134
#define ANA_STS1		0x2188
#define ANA_STS4		0x2194
#define ANA_STS5		0x2198
#define ANA_END			0x2290
/* PMIC globals, raw ADI addresses (not codec registers) */
#define GLB_ARM_MODULE_EN	0x1808
#define GLB_ARM_CLK_EN		0x180c
#define GLB_SOFT_RST0		0x1814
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
/* ANA_PMU7 / ANA_PMU8 / ANA_STS5 */
#define CP_NEG_PD_VNEG		BIT(10)
#define CP_NEG_PD_FLYP		BIT(9)
#define CP_NEG_PD_FLYN		BIT(8)
#define CP_NEG_PD_ALL		(CP_NEG_PD_VNEG | CP_NEG_PD_FLYP | CP_NEG_PD_FLYN)
#define CP_NEG_CLIMIT_EN	BIT(6)
#define CP_NEG_SHDT_FLYP_EN	BIT(3)
#define CP_NEG_SHDT_FLYN_EN	BIT(2)
#define CP_NEG_SHDT_VCPN_EN	BIT(1)
#define CP_NEG_SHDT_PGSEL	BIT(0)
/* ANA_STS5. The header names bit 2 CP_NEG_SH_FLAG (sprd-codec.h:1666).
 * The vendor's cp_short_check expression BIT(CP_NEG_SH_FLAG)
 * (sprd-codec.c:2241) tests bit 4. The probe check mirrors that bit-4
 * test. With the CP running both bits must read clear, as on the vendor kernel (the tablet
 * a test run/a test run: ANA_STS5 0x0000 with CP_EN set).
 */
#define STS5_CP_NEG_SH		BIT(2)
#define STS5_VENDOR_SH_TEST	BIT(4)
#define STS5_CP_RUNNING_BAD	(STS5_CP_NEG_SH | STS5_VENDOR_SH_TEST)
/* ANA_CLK0 */
#define ANA_CLK_EN		BIT(15)
#define CLK_DCL_32K_EN		BIT(13)
#define CLK_DCL_6M5_EN		BIT(12)
#define CLK_DIG_6M5_EN		BIT(11)
#define CLK_DAC_EN		BIT(8)
#define CLK_CP_EN		BIT(7)
/* ANA_DCL0 / ANA_DCL1 */
#define RSTN_AUD_DCL_32K	BIT(15)
#define RSTN_AUD_DIG_DRV_SOFT	BIT(10)
#define RSTN_AUD_HPDPOP		BIT(9)
#define RSTN_AUD_DIG_DCL	BIT(0)
#define RSTN_AUD_DIG_INTC	BIT(10)
#define DCL_EN			BIT(9)
#define DIG_CLK_INTC_EN		BIT(8)
#define DIG_CLK_HPDPOP_EN	BIT(4)
#define DIG_CLK_DRV_SOFT_EN	BIT(1)
/* ANA_CDC5 / 7 / 9 / 10 / 13 / 14 */
#define DA_IG			GENMASK(8, 7)
#define DAL_EN			BIT(4)
#define DAR_EN			BIT(3)
#define DALR_OS_EN		BIT(2)
#define DALR_OS			GENMASK(1, 0)
#define HPL_G			GENMASK(7, 4)
#define HPR_G			GENMASK(3, 0)
#define SDAPA			BIT(4)
#define SDALHPL			BIT(3)
#define SDARHPR			BIT(2)
#define SDALRCV			BIT(0)
#define HPL_EN			BIT(3)
#define HPR_EN			BIT(2)
#define HPBUF_EN		BIT(1)
#define RCV_EN			BIT(0)
#define HPRCV_IBIAS_SEL		(BIT(3) | BIT(2))
#define PA_EN			BIT(6)
#define PA_D_EN			BIT(5)
/* ANA_DCL10 / 11 / 14 / STS1 */
#define CP_AD_CMP_CAL_AVG	GENMASK(15, 14)
#define CP_AD_CMP_CAL_EN	BIT(13)
#define CP_AD_CMP_AUTO_CAL_EN	BIT(12)
#define CP_POS_SOFT_EN		BIT(11)
#define CP_NEG_SOFT_EN		BIT(5)
#define CP_AD_CMP_AUTO_CAL_RANGE BIT(15)
#define CP_NEG_HV		GENMASK(15, 8)
#define CP_NEG_LV		GENMASK(7, 0)
#define HPL_DPOP_DVLD		BIT(3)
#define HPR_DPOP_DVLD		BIT(2)
/* digital bits */
#define DAC_EN_L		BIT(0)
#define DAC_EN_R		BIT(2)
#define DAC_LR_SEL		BIT(1)
#define DAC_MUTE_EN		BIT(15)
#define DAC_MUTE_CTL		BIT(14)
#define DAC_FS_MODE		GENMASK(3, 0)
#define DAC_FS_48000		1
#define LP_DAC_EN_L		BIT(2)
#define LP_DAC_EN_R		BIT(4)

/* Stage B fixed gains. Raw values only; their polarity is not proven.
 * Music/Handsfree in vendor audio_params/sprd/codec.xml parks the unused
 * earpiece at raw 0x0f, which suggests 0x0f is the most attenuated HP raw
 * value too (inferred). Zero samples and both PAs in reset make the level
 * irrelevant for this stage.
 */
#define HP_RAW			0x0f
#define DA_IG_RAW		0
#define HP_GAINS		(FIELD_PREP_CONST(HPL_G, HP_RAW) | FIELD_PREP_CONST(HPR_G, HP_RAW))
#define DA_IG_VAL		FIELD_PREP_CONST(DA_IG, DA_IG_RAW)

#define SDM_RAMP_MAX		0x2000

struct sc2730 {
	struct device *dev;
	struct roc1_sc2730_cfg cfg;
	struct mutex dig_lock;
	unsigned int dig_count;
	bool dpop_valid;
	u32 sts0_start;
	bool cp_stop_read;
	u32 cp_stop_pmu0;
	u32 cp_stop_sts5;
	/* Daily-audio tone stream: the vendor digital open value. */
	bool unmute;
};

/* Charge pump state for the logs: enables (PMU0), power-down switches and
 * current limit (PMU7), short-test switches (PMU8), soft start (DCL10),
 * negative-rail trim (DCL14), soft-start status (STS4) and flags (STS5).
 * Raw ADI addresses; the analog register block must be enabled.
 */
static const unsigned int cp_regs[] = {
	ANA_PMU0, ANA_PMU7, ANA_PMU8, ANA_DCL10, ANA_DCL14, ANA_STS4, ANA_STS5,
};

static int cp_log(struct regmap *adi, const char *when, u32 *pmu0, u32 *sts5)
{
	u32 v[ARRAY_SIZE(cp_regs)];
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(cp_regs); i++) {
		ret = regmap_read(adi, cp_regs[i] - 0x1000, &v[i]);
		if (ret)
			return ret;
	}
	pr_info("roc1-sc2730: cp %s pmu0=%04x pmu7=%04x pmu8=%04x dcl10=%04x dcl14=%04x sts4=%04x sts5=%04x\n",
		when, v[0], v[1], v[2], v[3], v[4], v[5], v[6]);
	if (pmu0)
		*pmu0 = v[0];
	if (sts5)
		*sts5 = v[6];
	return 0;
}

static void wait_ms(unsigned int ms)
{
	if (ms < 20)
		usleep_range(ms * 1000, ms * 1000 + 200);
	else
		msleep(ms);
}

/* codec_digital_reg_enable/disable: AUD_EB around every digital access. */
static int dig_get(struct sc2730 *c)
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

static void dig_put(struct sc2730 *c)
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
	struct sc2730 *c = snd_soc_component_get_drvdata(comp);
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
	struct sc2730 *c = snd_soc_component_get_drvdata(comp);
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

static struct sc2730 *w_codec(struct snd_soc_dapm_widget *w, struct snd_soc_component **comp)
{
	*comp = snd_soc_dapm_to_component(w->dapm);
	return snd_soc_component_get_drvdata(*comp);
}

/* vreg_enable/vreg_disable: the analog register block. The once-per-boot
 * analog soft reset already ran in roc1_sc2730_cp_short_check.
 */
static int vreg_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;
	struct sc2730 *c = w_codec(w, &comp);

	return regmap_update_bits(c->cfg.adi, GLB_ARM_MODULE_EN, BIT(4),
				  SND_SOC_DAPM_EVENT_ON(event) ? BIT(4) : 0);
}

/* sprd_codec_power_enable/disable plus the Stage B fixed gains. */
static int analog_power_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;
	struct sc2730 *c = w_codec(w, &comp);
	struct regmap *adi = c->cfg.adi;
	u32 clk = BIT(7) | BIT(1) | BIT(0), rst = BIT(2) | BIT(1);
	bool on = SND_SOC_DAPM_EVENT_ON(event);
	unsigned int val;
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
	ret = upd(comp, ANA_CDC7, HPL_G | HPR_G, HP_GAINS) ?:
	      upd(comp, ANA_CDC5, DA_IG, DA_IG_VAL);
	if (ret)
		return ret;
	val = snd_soc_component_read(comp, ANA_CDC7);
	if ((val & (HPL_G | HPR_G)) != HP_GAINS)
		return -EIO;
	val = snd_soc_component_read(comp, ANA_CDC5);
	return (val & DA_IG) == DA_IG_VAL ? 0 : -EIO;
}

/* digital_power_event: access is held by the owner for the whole session. */
static int digital_power_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;
	struct sc2730 *c = w_codec(w, &comp);
	int ret;

	if (SND_SOC_DAPM_EVENT_OFF(event)) {
		dig_put(c);
		return 0;
	}
	ret = dig_get(c);
	if (ret)
		return ret;
	/* sprd_codec_digital_open, except: request the DAC soft mute. A
	 * daily-audio tone stream writes the vendor value instead: DAC_MUTE_EN
	 * clear, DAC_MUTE_CTL as it is (Stage C entry gate 1 is not met: the
	 * Stage B AUD_AUD_STS0 never changed, so the mute is not used).
	 */
	if (c->unmute)
		ret = upd(comp, AUD_DAC_CTL, DAC_MUTE_EN | DAC_FS_MODE, DAC_FS_48000);
	else
		ret = upd(comp, AUD_DAC_CTL, DAC_MUTE_EN | DAC_MUTE_CTL | DAC_FS_MODE,
			  DAC_MUTE_EN | DAC_MUTE_CTL | DAC_FS_48000);
	/* sprd_codec_sdm_init with NEED_SDM_RAMP (HPL, HP mix mode 0) */
	ret = ret ?: upd(comp, AUD_DAC_SDM_L, 0xffff, 0);
	ret = ret ?: upd(comp, AUD_DAC_SDM_H, 0xffff, 0);
	ret = ret ?: upd(comp, AUD_SDM_CTL0, 0xffff, 0);
	ret = ret ?: upd(comp, AUD_I2S_CTL, DAC_LR_SEL, DAC_LR_SEL);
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

static int cp_ad_cmp_cali_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;
	int ret;

	w_codec(w, &comp);
	if (SND_SOC_DAPM_EVENT_OFF(event))
		return 0;
	ret = upd(comp, ANA_CDC13, HPRCV_IBIAS_SEL, 0) ?:
	      upd(comp, ANA_DCL10, CP_AD_CMP_CAL_AVG, FIELD_PREP(CP_AD_CMP_CAL_AVG, 1)) ?:
	      upd(comp, ANA_DCL10, CP_AD_CMP_AUTO_CAL_EN, CP_AD_CMP_AUTO_CAL_EN) ?:
	      upd(comp, ANA_DCL11, CP_AD_CMP_AUTO_CAL_RANGE, 0) ?:
	      upd(comp, ANA_PMU0, CP_AD_EN, CP_AD_EN) ?:
	      upd(comp, ANA_DCL10, CP_AD_CMP_CAL_EN, CP_AD_CMP_CAL_EN);
	wait_ms(3);
	return ret;
}

static int cp_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;
	struct sc2730 *c = w_codec(w, &comp);
	u32 neg;
	int ret;

	if (SND_SOC_DAPM_EVENT_OFF(event))
		return upd(comp, ANA_PMU0, CP_AD_EN | CP_EN, 0) ?:
		       upd(comp, ANA_PMU7, CP_NEG_PD_ALL, CP_NEG_PD_ALL);
	ret = upd(comp, ANA_DCL10, CP_POS_SOFT_EN, CP_POS_SOFT_EN);
	/* 1.62 V negative rail from the efuse, as the vendor computes it */
	neg = ((c->cfg.neg_cp_efuse >> 7) & 0xff) * 162 / 165;
	ret = ret ?: upd(comp, ANA_DCL14, CP_NEG_HV, FIELD_PREP(CP_NEG_HV, neg));
	neg = neg * 110 / 165;
	ret = ret ?: upd(comp, ANA_DCL14, CP_NEG_LV, FIELD_PREP(CP_NEG_LV, neg));
	ret = ret ?: upd(comp, ANA_DCL10, CP_NEG_SOFT_EN, CP_NEG_SOFT_EN);
	usleep_range(100, 110);
	ret = ret ?: upd(comp, ANA_PMU7, CP_NEG_PD_ALL, 0);
	ret = ret ?: upd(comp, ANA_PMU0, CP_AD_EN, CP_AD_EN);
	usleep_range(50, 80);
	ret = ret ?: upd(comp, ANA_PMU0, CP_EN, CP_EN);
	wait_ms(1);
	return ret;
}

static int hp_depop_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;

	w_codec(w, &comp);
	if (SND_SOC_DAPM_EVENT_OFF(event))
		return 0;
	/* HP_DPOP_EN | AUTO | FDIN | FDOUT | HPL_CHG | HPR_CHG */
	return upd(comp, ANA_DCL5, 0xff, 0x7b) ?:
	       upd(comp, ANA_CDC13, HPRCV_IBIAS_SEL, HPRCV_IBIAS_SEL);
}

static int wait10_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	wait_ms(10);
	return 0;
}

static int hp_path_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;

	w_codec(w, &comp);
	/* Vendor writes 0x5650 under mask 0xff. */
	return upd(comp, ANA_CDC11, 0xff, 0x5650 & 0xff);
}

static int sdm_ramp(struct snd_soc_component *comp, bool on)
{
	unsigned int val;
	int ret = 0;

	if (on) {
		ret = upd(comp, AUD_DAC_SDM_L, 0xffff, 0) ?: upd(comp, AUD_DAC_SDM_H, 0xffff, 0);
		for (val = 0; !ret && val <= SDM_RAMP_MAX; val += 0x20) {
			ret = upd(comp, AUD_DAC_SDM_L, 0xffff, val);
			usleep_range(500, 510);
		}
		return ret;
	}
	val = snd_soc_component_read(comp, AUD_DAC_SDM_L);
	while (!ret && val > 0x20) {
		val -= 0x20;
		ret = upd(comp, AUD_DAC_SDM_L, 0xffff, val);
		usleep_range(500, 510);
	}
	return ret ?: upd(comp, AUD_DAC_SDM_L, 0xffff, 0);
}

/* dalr_dc_os_event with NEED_SDM_RAMP true. A failed DPOP wait is logged
 * by the vendor; here it marks the route invalid for the START check.
 */
static int dalr_dc_os_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *comp;
	struct sc2730 *c = w_codec(w, &comp);
	bool on = SND_SOC_DAPM_EVENT_ON(event);
	unsigned int sts = 0;
	int i, ret;

	if (on) {
		ret = upd(comp, AUD_DAC_SDM_L, 0xffff, 0) ?: upd(comp, AUD_DAC_SDM_H, 0xffff, 0);
		ret = ret ?: upd(comp, ANA_CDC5, DALR_OS, 0);
		ret = ret ?: upd(comp, CFGA_ANA_ET1, GENMASK(13, 0), 0);
		ret = ret ?: upd(comp, ANA_CDC5, DAL_EN | DAR_EN, DAL_EN | DAR_EN);
		wait_ms(1);
		ret = ret ?: upd(comp, ANA_CDC9, SDALHPL | SDARHPR, SDALHPL | SDARHPR);
	} else {
		ret = sdm_ramp(comp, false);
		ret = ret ?: upd(comp, ANA_CDC9, SDALHPL | SDARHPR, 0);
		ret = ret ?: upd(comp, ANA_CDC5, DAL_EN | DAR_EN, 0);
	}
	for (i = 0; !ret && i < 20; i++) {
		sts = snd_soc_component_read(comp, ANA_STS1) & (HPL_DPOP_DVLD | HPR_DPOP_DVLD);
		if (on ? sts != 0 : sts == 0)
			break;
		wait_ms(10);
	}
	c->dpop_valid = on && !ret && i < 20;
	dev_info(c->dev, "DALR DC offset %s: dpop %s after %d polls sts1=%x\n",
		 on ? "on" : "off", i < 20 ? "ok" : "FAILED", i, sts);
	if (on && !ret)
		ret = sdm_ramp(comp, true);
	return ret;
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
	/* vendor supplies */
	SND_SOC_DAPM_SUPPLY_S("Analog Power", 0, SND_SOC_NOPM, 0, 0, analog_power_event,
			      SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_SUPPLY_S("Digital Power", 1, SND_SOC_NOPM, 0, 0, digital_power_event,
			      SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_SUPPLY_S("CP_LDO", 2, ANA_PMU0, 1, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("ANA_CLK", 1, ANA_CLK0, 15, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("CLK_DCL_6M5", 1, ANA_CLK0, 12, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("CLK_CP", 1, ANA_CLK0, 7, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("CLK_DAC", 1, ANA_CLK0, 8, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("CLK_DIG_6M5", 1, ANA_CLK0, 11, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("DIG_CLK_HPDPOP", 5, ANA_DCL1, 4, 0, NULL, 0),
	SND_SOC_DAPM_SUPPLY_S("DIG_CLK_DRV_SOFT", 5, ANA_DCL1, 1, 0, audio_dcl_event,
			      SND_SOC_DAPM_POST_PMU),
	SND_SOC_DAPM_SUPPLY_S("CP AD Cali", 5, SND_SOC_NOPM, 0, 0, cp_ad_cmp_cali_event,
			      SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_SUPPLY_S("CP", 4, SND_SOC_NOPM, 0, 0, cp_event,
			      SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
	/* DA route */
	SND_SOC_DAPM_DAC("DAC", ROC1_AP01_STREAM, SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_PGA_S("Digital DACL Switch", -4, AUD_TOP_CTL, 0, 0, NULL, 0),
	SND_SOC_DAPM_PGA_S("Digital DACR Switch", -4, AUD_TOP_CTL, 2, 0, NULL, 0),
	SND_SOC_DAPM_PGA_S("ADie Digital DACL Switch", -3, CFGA_LP_MODULE_CTRL, 2, 0, NULL, 0),
	SND_SOC_DAPM_PGA_S("ADie Digital DACR Switch", -3, CFGA_LP_MODULE_CTRL, 4, 0, NULL, 0),
	SND_SOC_DAPM_PGA("DAC Gain", SND_SOC_NOPM, 0, 0, NULL, 0),
	/* HP */
	SND_SOC_DAPM_PGA_S("DACL Switch", 110, SND_SOC_NOPM, 0, 0, NULL, 0),
	SND_SOC_DAPM_PGA_S("DACR Switch", 110, SND_SOC_NOPM, 0, 0, NULL, 0),
	SND_SOC_DAPM_PGA_S("DALR DC Offset", 130, ANA_CDC5, 2, 0, dalr_dc_os_event,
			   SND_SOC_DAPM_POST_PMU | SND_SOC_DAPM_PRE_PMD),
	SND_SOC_DAPM_PGA("HPL Gain", SND_SOC_NOPM, 0, 0, NULL, 0),
	SND_SOC_DAPM_PGA("HPR Gain", SND_SOC_NOPM, 0, 0, NULL, 0),
	SND_SOC_DAPM_MIXER("HPL Mixer", SND_SOC_NOPM, 0, 0, NULL, 0),
	SND_SOC_DAPM_MIXER("HPR Mixer", SND_SOC_NOPM, 0, 0, NULL, 0),
	SND_SOC_DAPM_PGA_S("HP DEPOP", 100, SND_SOC_NOPM, 0, 0, hp_depop_event,
			   SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_PRE_PMD),
	SND_SOC_DAPM_PGA_S("HP BUF Switch", 101, ANA_CDC10, 1, 0, wait10_event,
			   SND_SOC_DAPM_POST_PMU | SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_PGA_S("HPL Switch", 105, ANA_CDC10, 3, 0, wait10_event,
			   SND_SOC_DAPM_POST_PMU),
	SND_SOC_DAPM_PGA_S("HPR Switch", 106, ANA_CDC10, 2, 0, wait10_event,
			   SND_SOC_DAPM_POST_PMU),
	SND_SOC_DAPM_PGA_E("HPL Path", SND_SOC_NOPM, 0, 0, NULL, 0, hp_path_event,
			   SND_SOC_DAPM_PRE_PMU),
	SND_SOC_DAPM_OUTPUT("HP Pin"),
};

/* vendor sprd_codec_intercon restricted to DAC -> HP Pin. The two "HPL
 * EAR Sel" demuxes are fixed at HPL, so their HPL legs become plain routes.
 */
static const struct snd_soc_dapm_route routes[] = {
	{"VB", NULL, "VREG"},
	{"BG", NULL, "VB"}, {"BIAS", NULL, "VB"}, {"DCL", NULL, "VB"},
	{"DIG_CLK_INTC", NULL, "DCL"}, {"CLK_DCL_32K", NULL, "DCL"},
	{"Analog Power", NULL, "BIAS"},
	{"ANA_CLK", NULL, "Analog Power"},
	{"CLK_DCL_32K", NULL, "ANA_CLK"},
	{"CLK_DCL_6M5", NULL, "CLK_DCL_32K"},
	{"CLK_DIG_6M5", NULL, "CLK_DCL_6M5"},
	{"CLK_DAC", NULL, "CLK_DIG_6M5"},
	{"CLK_DAC", NULL, "DCL"},
	{"CLK_DAC", NULL, "DIG_CLK_DRV_SOFT"},
	{"CLK_DAC", NULL, "Digital Power"},
	{"CLK_DAC", NULL, "BG"},
	{"DIG_CLK_HPDPOP", NULL, "DIG_CLK_INTC"},
	{"DAC", NULL, "CLK_DAC"},
	{"Digital DACL Switch", NULL, "DAC"},
	{"Digital DACR Switch", NULL, "DAC"},
	{"ADie Digital DACL Switch", NULL, "Digital DACL Switch"},
	{"ADie Digital DACR Switch", NULL, "Digital DACR Switch"},
	{"DAC Gain", NULL, "ADie Digital DACL Switch"},
	{"DAC Gain", NULL, "ADie Digital DACR Switch"},
	{"CP AD Cali", NULL, "CLK_CP"},
	{"CP", NULL, "CP AD Cali"},
	{"CP", NULL, "CP_LDO"},
	{"HP DEPOP", NULL, "CP"},
	{"HP DEPOP", NULL, "DIG_CLK_HPDPOP"},
	{"DACL Switch", NULL, "DAC Gain"},
	{"DACR Switch", NULL, "DAC Gain"},
	{"HPL Path", NULL, "DACL Switch"},
	{"HPL Mixer", NULL, "HPL Path"},
	{"HPR Mixer", NULL, "DACR Switch"},
	{"HP DEPOP", NULL, "HPL Mixer"},
	{"HP DEPOP", NULL, "HPR Mixer"},
	{"DALR DC Offset", NULL, "HP DEPOP"},
	{"HP BUF Switch", NULL, "DALR DC Offset"},
	{"HPL Switch", NULL, "HP BUF Switch"},
	{"HPR Switch", NULL, "HP BUF Switch"},
	{"HPL Gain", NULL, "HPL Switch"},
	{"HPR Gain", NULL, "HPR Switch"},
	{"HP Pin", NULL, "HPL Gain"},
	{"HP Pin", NULL, "HPR Gain"},
};

struct expect {
	unsigned int reg, mask, val;
	const char *name;
};

/* The muted, powered route at START: supplies, CP and depop up, both DACs
 * and HP drivers on, DACL->HPL/DACR->HPR only, internal PA and receiver
 * off, fixed gains, DAC soft mute requested and DC offset settled. A zero
 * mask is logged only.
 */
static const struct expect running[] = {
	{ ANA_PMU0, VB_EN | VB_SLEEP_EN | BG_EN | BIAS_EN | CP_EN | CP_AD_EN | CP_LDO_EN,
	  VB_EN | BG_EN | BIAS_EN | CP_EN | CP_AD_EN | CP_LDO_EN, "ANA_PMU0" },
	/* the vendor kernel runs its CP with PMU7 0x0001: switches on, current limit off */
	{ ANA_PMU7, CP_NEG_PD_ALL | CP_NEG_CLIMIT_EN, 0, "ANA_PMU7" },
	{ ANA_PMU8, CP_NEG_SHDT_VCPN_EN | CP_NEG_SHDT_FLYP_EN | CP_NEG_SHDT_FLYN_EN | CP_NEG_SHDT_PGSEL,
	  0, "ANA_PMU8" },
	{ ANA_DCL10, 0, 0, "ANA_DCL10" },	/* soft start; record only */
	{ ANA_DCL14, 0, 0, "ANA_DCL14" },	/* efuse trim; record only */
	{ ANA_STS4, 0, 0, "ANA_STS4" },	/* soft-start status; record only */
	{ ANA_STS5, STS5_CP_RUNNING_BAD, 0, "ANA_STS5" },
	{ ANA_CLK0, ANA_CLK_EN | CLK_DCL_32K_EN | CLK_DCL_6M5_EN | CLK_DIG_6M5_EN | CLK_DAC_EN | CLK_CP_EN,
	  ANA_CLK_EN | CLK_DCL_32K_EN | CLK_DCL_6M5_EN | CLK_DIG_6M5_EN | CLK_DAC_EN | CLK_CP_EN, "ANA_CLK0" },
	{ ANA_DCL1, DCL_EN | DIG_CLK_INTC_EN | DIG_CLK_HPDPOP_EN | DIG_CLK_DRV_SOFT_EN,
	  DCL_EN | DIG_CLK_INTC_EN | DIG_CLK_HPDPOP_EN | DIG_CLK_DRV_SOFT_EN, "ANA_DCL1" },
	{ ANA_DCL5, 0, 0, "ANA_DCL5" },		/* depop setup 0x7b; record only */
	{ ANA_STS1, 0, 0, "ANA_STS1" },		/* DPOP DVLD: judged via dpop_valid */
	{ ANA_CDC5, DA_IG | DAL_EN | DAR_EN | DALR_OS_EN | DALR_OS,
	  DA_IG_VAL | DAL_EN | DAR_EN | DALR_OS_EN, "ANA_CDC5" },
	{ ANA_CDC7, HPL_G | HPR_G, HP_GAINS, "ANA_CDC7" },
	{ ANA_CDC9, SDAPA | SDALHPL | SDARHPR | SDALRCV, SDALHPL | SDARHPR, "ANA_CDC9" },
	{ ANA_CDC10, HPL_EN | HPR_EN | HPBUF_EN | RCV_EN, HPL_EN | HPR_EN | HPBUF_EN, "ANA_CDC10" },
	{ ANA_CDC14, PA_EN | PA_D_EN, 0, "ANA_CDC14" },
	{ AUD_TOP_CTL, DAC_EN_L | DAC_EN_R, DAC_EN_L | DAC_EN_R, "AUD_TOP_CTL" },
	{ CFGA_LP_MODULE_CTRL, LP_DAC_EN_L | LP_DAC_EN_R, LP_DAC_EN_L | LP_DAC_EN_R, "LP_MODULE" },
	{ AUD_DAC_CTL, DAC_FS_MODE, DAC_FS_48000, "AUD_DAC_CTL" },
	{ AUD_I2S_CTL, DAC_LR_SEL, DAC_LR_SEL, "AUD_I2S_CTL" },
};

/* After close every playback-path enable is off again. */
static const struct expect idle[] = {
	{ ANA_PMU0, VB_EN | BG_EN | BIAS_EN | CP_EN | CP_AD_EN | CP_LDO_EN, 0, "ANA_PMU0" },
	{ ANA_PMU7, CP_NEG_PD_ALL | CP_NEG_CLIMIT_EN, CP_NEG_PD_ALL, "ANA_PMU7" },
	{ ANA_STS5, 0, 0, "ANA_STS5" },	/* CP off; record only */
	{ ANA_CLK0, ANA_CLK_EN | CLK_DCL_32K_EN | CLK_DCL_6M5_EN | CLK_DIG_6M5_EN | CLK_DAC_EN | CLK_CP_EN,
	  0, "ANA_CLK0" },
	{ ANA_DCL1, DCL_EN | DIG_CLK_INTC_EN | DIG_CLK_HPDPOP_EN | DIG_CLK_DRV_SOFT_EN, 0, "ANA_DCL1" },
	{ ANA_CDC5, DAL_EN | DAR_EN | DALR_OS_EN, 0, "ANA_CDC5" },
	{ ANA_CDC9, SDAPA | SDALHPL | SDARHPR | SDALRCV, 0, "ANA_CDC9" },
	{ ANA_CDC10, HPL_EN | HPR_EN | HPBUF_EN | RCV_EN, 0, "ANA_CDC10" },
	{ ANA_CDC14, PA_EN | PA_D_EN, 0, "ANA_CDC14" },
	{ AUD_TOP_CTL, DAC_EN_L | DAC_EN_R, 0, "AUD_TOP_CTL" },
	{ CFGA_LP_MODULE_CTRL, LP_DAC_EN_L | LP_DAC_EN_R, 0, "LP_MODULE" },
};

static int check(struct snd_soc_component *comp, const struct expect *e, int n,
		 const char *what)
{
	struct sc2730 *c = snd_soc_component_get_drvdata(comp);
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

static int dai_hw_params(struct snd_pcm_substream *s, struct snd_pcm_hw_params *p,
			 struct snd_soc_dai *dai)
{
	/* sprd_codec_pcm_hw_params with fixed-sample-rate 48000 */
	if (params_rate(p) != 48000)
		return -EINVAL;
	return upd(dai->component, AUD_DAC_CTL, DAC_FS_MODE, DAC_FS_48000);
}

/* The DAC mute status field has no source-backed encoding: it is
 * recorded at START (DSP clocks running) and at STOP, never judged.
 */
static int dai_trigger(struct snd_pcm_substream *s, int cmd, struct snd_soc_dai *dai)
{
	struct snd_soc_component *comp = dai->component;
	struct sc2730 *c = snd_soc_component_get_drvdata(comp);

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
		c->sts0_start = snd_soc_component_read(comp, AUD_AUD_STS0);
		dev_info(c->dev, "start AUD_AUD_STS0=%04x\n", c->sts0_start);
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
		dev_info(c->dev, "stop AUD_AUD_STS0=%04x AUD_DAC_CTL=%04x\n",
			 snd_soc_component_read(comp, AUD_AUD_STS0),
			 snd_soc_component_read(comp, AUD_DAC_CTL));
		/* The CP after the whole stream, still powered: judged at idle. */
		c->cp_stop_read = !cp_log(c->cfg.adi, "stop", &c->cp_stop_pmu0,
					  &c->cp_stop_sts5);
		return 0;
	default:
		return -EINVAL;
	}
}

static const struct snd_soc_dai_ops dai_ops = {
	.hw_params = dai_hw_params,
	.trigger = dai_trigger,
};

static struct snd_soc_dai_driver dai_drv = {
	.name = ROC1_SC2730_DAI,
	.playback = {
		.stream_name = ROC1_AP01_STREAM,
		.channels_min = 2, .channels_max = 2,
		.rates = SNDRV_PCM_RATE_48000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE,
	},
	.ops = &dai_ops,
};

static const struct snd_soc_component_driver comp_drv = {
	.name = "roc1-sc2730-silence",
	.read = codec_read,
	.write = codec_write,
	.dapm_widgets = widgets,
	.num_dapm_widgets = ARRAY_SIZE(widgets),
	.dapm_routes = routes,
	.num_dapm_routes = ARRAY_SIZE(routes),
	.endianness = 1,
};

int roc1_sc2730_codec_register(struct device *dev, const struct roc1_sc2730_cfg *cfg)
{
	struct sc2730 *c;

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

/* Called by the VBC DAI at START before any FIFO or request enable: the
 * DAPM path must be up exactly as the muted route expects.
 */
int roc1_sc2730_route_check(struct device *dev)
{
	struct sc2730 *c = dev_get_drvdata(dev);
	struct snd_soc_component *comp = snd_soc_lookup_component(dev, NULL);
	unsigned int val, want, mask;
	int ret;

	if (!c || !comp)
		return -ENODEV;
	c->cp_stop_read = false;
	ret = check(comp, running, ARRAY_SIZE(running), "start");
	/* The mute request as digital open wrote it (Stage B: both bits set). */
	val = snd_soc_component_read(comp, AUD_DAC_CTL);
	want = c->unmute ? 0 : DAC_MUTE_EN | DAC_MUTE_CTL;
	mask = c->unmute ? DAC_MUTE_EN : DAC_MUTE_EN | DAC_MUTE_CTL;
	dev_info(dev, "start mute request %s AUD_DAC_CTL=%04x\n",
		 c->unmute ? "off (tone stream)" : "on", val);
	if ((val & mask) != want) {
		dev_err(dev, "start AUD_DAC_CTL mask %04x want %04x\n", mask, want);
		ret = ret ?: -EIO;
	}
	dev_info(dev, "pre-start AUD_AUD_STS0=%04x dpop=%d\n",
		 snd_soc_component_read(comp, AUD_AUD_STS0), c->dpop_valid);
	if (!ret && !c->dpop_valid)
		ret = -EIO;
	if (!ret)
		dev_info(dev, "%s route verified\n", c->unmute ? "tone" : "muted");
	return ret;
}

void roc1_sc2730_set_unmute(struct device *dev, bool unmute)
{
	struct sc2730 *c = dev_get_drvdata(dev);

	if (c)
		c->unmute = unmute;
}

int roc1_sc2730_idle_check(struct device *dev)
{
	struct sc2730 *c = dev_get_drvdata(dev);
	struct snd_soc_component *comp = snd_soc_lookup_component(dev, NULL);
	int ret;

	if (!c || !comp)
		return -ENODEV;
	if (c->dig_count) {
		dev_err(dev, "digital clock still held (%u)\n", c->dig_count);
		return -EBUSY;
	}
	/* Stage C gate 4: ANA_STS5 bits 2 and 4 clear with the CP running. */
	if (!c->cp_stop_read) {
		dev_err(dev, "cp running ANA_STS5 FAILED: no read at stop\n");
		return -EIO;
	}
	if (!(c->cp_stop_pmu0 & CP_EN) || (c->cp_stop_sts5 & STS5_CP_RUNNING_BAD)) {
		dev_err(dev, "cp running stop pmu0=%04x ANA_STS5=%04x mask %04lx want 0000\n",
			c->cp_stop_pmu0, c->cp_stop_sts5, STS5_CP_RUNNING_BAD);
		return -EIO;
	}
	dev_info(dev, "cp running ANA_STS5=%04x at stop, bits 2 and 4 clear\n", c->cp_stop_sts5);
	/* Analog reads need the register block enabled; restore it off. */
	ret = regmap_update_bits(c->cfg.adi, GLB_ARM_MODULE_EN, BIT(4), BIT(4));
	if (ret)
		return ret;
	ret = check(comp, idle, ARRAY_SIZE(idle), "idle");
	return regmap_update_bits(c->cfg.adi, GLB_ARM_MODULE_EN, BIT(4), 0) ?: ret;
}

/* The vendor probe sequence before any stream: first VREG enable with the
 * analog soft reset, VB on/STANDBY/off, then cp_short_check with BG and
 * BIAS written directly (no regulator core).
 *
 * On the vendor kernel cp_short_check returns before any write:
 * sprd_codec_probe calls it right after snd_soc_register_codec, and
 * sprd_codec->codec is set only in sprd_codec_soc_probe, at card bind
 * (UBports e81d25a48 sprd-codec.c:2201, :3868, :4223; 4.14
 * snd_soc_register_codec does not probe). the vendor kernel logs one VREG enable at that
 * probe, not the second one BG would cause, and runs its CP with
 * CP_NEG_CLIMIT_EN clear (PMU7 0x0001). So the test here is our own, and
 * it restores CP_NEG_CLIMIT_EN to clear with readback: the CP then runs
 * in the the vendor kernel register state. Leaves the analog block off again.
 */
int roc1_sc2730_cp_short_check(struct regmap *adi, u32 *stat)
{
	static const u32 pd[] = {
		CP_NEG_PD_VNEG | CP_NEG_PD_FLYN, CP_NEG_PD_VNEG | CP_NEG_PD_FLYN,
		CP_NEG_PD_VNEG | CP_NEG_PD_FLYP, CP_NEG_PD_VNEG | CP_NEG_PD_FLYP,
		CP_NEG_PD_FLYP | CP_NEG_PD_FLYN, CP_NEG_PD_FLYP | CP_NEG_PD_FLYN,
	};
	static const u32 sh[] = {
		CP_NEG_SHDT_FLYP_EN | CP_NEG_SHDT_PGSEL, CP_NEG_SHDT_FLYP_EN,
		CP_NEG_SHDT_FLYN_EN | CP_NEG_SHDT_PGSEL, CP_NEG_SHDT_FLYN_EN,
		CP_NEG_SHDT_VCPN_EN | CP_NEG_SHDT_PGSEL, CP_NEG_SHDT_VCPN_EN,
	};
	u32 shm = CP_NEG_SHDT_VCPN_EN | CP_NEG_SHDT_FLYP_EN | CP_NEG_SHDT_FLYN_EN | CP_NEG_SHDT_PGSEL;
	u32 rst = BIT(13) | BIT(12) | BIT(8), flag = 0, pmu7 = 0, i;
	int ret, off;

	/* first VREG enable of the boot: analog soft reset */
	ret = regmap_update_bits(adi, GLB_ARM_MODULE_EN, BIT(4), BIT(4)) ?:
	      cp_log(adi, "entry", NULL, NULL) ?:
	      regmap_update_bits(adi, GLB_SOFT_RST0, rst, rst);
	udelay(10);
	ret = ret ?: regmap_update_bits(adi, GLB_SOFT_RST0, rst, 0);
	/* sprd_codec_power_regulator_init: VB on, STANDBY, off */
	ret = ret ?: regmap_update_bits(adi, ANA_PMU0 - 0x1000, VB_EN, VB_EN);
	ret = ret ?: regmap_update_bits(adi, ANA_PMU0 - 0x1000, VB_SLEEP_EN, VB_SLEEP_EN);
	ret = ret ?: regmap_update_bits(adi, ANA_PMU0 - 0x1000, VB_EN, 0);
	ret = ret ?: cp_log(adi, "reset", NULL, NULL);
	/* cp_short_check: BG and BIAS (VB as their parent) */
	ret = ret ?: regmap_update_bits(adi, ANA_PMU0 - 0x1000, VB_EN, VB_EN);
	ret = ret ?: regmap_update_bits(adi, ANA_PMU0 - 0x1000, BG_EN | BIAS_EN, BG_EN | BIAS_EN);
	usleep_range(100, 150);
	ret = ret ?: cp_log(adi, "bias", NULL, NULL);
	ret = ret ?: regmap_update_bits(adi, ANA_PMU7 - 0x1000, CP_NEG_CLIMIT_EN, CP_NEG_CLIMIT_EN);
	usleep_range(50, 100);
	ret = ret ?: cp_log(adi, "climit", NULL, NULL);
	for (i = 0; !ret && i < ARRAY_SIZE(pd); i++) {
		ret = regmap_update_bits(adi, ANA_PMU7 - 0x1000, CP_NEG_PD_ALL, pd[i]) ?:
		      regmap_update_bits(adi, ANA_PMU8 - 0x1000, shm, sh[i]);
		msleep(20);
		ret = ret ?: regmap_read(adi, ANA_STS5 - 0x1000, &flag);
		if (!ret)
			pr_info("roc1-sc2730: cp short config %u ANA_STS5=%04x\n", i + 1, flag);
		if (!ret && (flag & STS5_VENDOR_SH_TEST))
			break;
	}
	/* BG and BIAS still on: shows whether bit 2 follows CP_NEG_CLIMIT_EN */
	off = regmap_update_bits(adi, ANA_PMU7 - 0x1000, CP_NEG_PD_ALL | CP_NEG_CLIMIT_EN,
				 CP_NEG_PD_ALL) ?:
	      regmap_update_bits(adi, ANA_PMU8 - 0x1000, shm, 0);
	usleep_range(50, 100);
	off = off ?: cp_log(adi, "restored", NULL, NULL) ?:
	      regmap_read(adi, ANA_PMU7 - 0x1000, &pmu7);
	if (!off && (pmu7 & (CP_NEG_PD_ALL | CP_NEG_CLIMIT_EN)) != CP_NEG_PD_ALL)
		off = -EIO;
	off = regmap_update_bits(adi, ANA_PMU0 - 0x1000, BG_EN | BIAS_EN, 0) ?:
	      regmap_update_bits(adi, ANA_PMU0 - 0x1000, VB_EN, 0) ?:
	      regmap_update_bits(adi, GLB_ARM_MODULE_EN, BIT(4), 0) ?: off;
	if (ret || off)
		return ret ?: off;
	/* vendor enum CP_SHORT_T: 0 none, 1..6 the failing configuration */
	*stat = i < ARRAY_SIZE(pd) ? i + 1 : 0;
	return 0;
}
