// SPDX-License-Identifier: GPL-2.0-only
/* AP01 capture side of the VBC: the AP record FIFO pair, its AD SRC and
 * the AD0/AD1 DMA requests. Register layout and sequence from UBports
 * e81d25a48 sound/soc/sprd/dai/vbc/v4/{vbc-dai.c,vbc-phy-v4.[ch]}:
 * ap_hw_params (full watermark, data format, AD SRC for NORMAL_AP01
 * capture), ap_trigger (clear, FIFO enable, DMA enable; reverse at stop)
 * and scene_normal_trigger (DSP HW_TRIGGER at start only). The DSP owns
 * the VBC DSP side; it is configured by the owner's STARTUP.
 */
#include <linux/bitfield.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include "roc1-mic.h"

#define RCD_CTRL	0x24	/* REG_VBC_AUDRCD_FIFO_CTRL */
#define RCD_FULL_LVL	GENMASK(23, 16)
#define RCD_FORMAT	GENMASK(10, 9)
#define VBC_DAT_L16	3
#define RCD_WATERMARK	160	/* VBC_AUDREC01_FULL_WATERMARK at 48 kHz */
#define SRC_CTRL	0x28	/* REG_VBC_AUD_SRC_CTRL */
#define AP01_SRC_MODE	GENMASK(7, 4)
#define SRC_MODE_48000	0
#define AUD_EN		0x2c
#define RCD_FIFO_EN	GENMASK(13, 12)	/* BIT_RF_AUDRCD_AP_FIFO0/1_EN */
#define RCD_SRC_EN	GENMASK(3, 2)	/* BIT_AP01_RCD_SRC_EN_0/1 */
#define AUD_CLR		0x30
#define RCD_CLEAR	BIT(3)		/* BIT_RF_AUDRCD_FIFO_CLR */
#define RCD0_STS	0x3c
#define RCD1_STS	0x40
#define DMA_EN		0x50
#define AD01_EN		GENMASK(3, 2)	/* BIT_RF_AUDRCD_DMA_AD0/1_EN */

/* ap_vbc_reg_update: read-modify-write, then read back under the mask. */
static int update(void __iomem *reg, u32 mask, u32 bits)
{
	writel((readl(reg) & ~mask) | bits, reg);
	return (readl(reg) & mask) == bits ? 0 : -EIO;
}

static int vbc_open(struct snd_pcm_substream *s, struct snd_soc_dai *dai)
{
	struct roc1_mic_vbc *v = dev_get_drvdata(dai->dev);

	if (!s->pcm->nonatomic || s->stream != SNDRV_PCM_STREAM_CAPTURE)
		return -EINVAL;
	return v->open(v);
}

static int vbc_params(struct snd_pcm_substream *s, struct snd_pcm_hw_params *p,
		      struct snd_soc_dai *dai)
{
	struct roc1_mic_vbc *v = dev_get_drvdata(dai->dev);
	int ret;

	if (params_rate(p) != 48000 || params_channels(p) != 2 ||
	    params_format(p) != SNDRV_PCM_FORMAT_S16_LE)
		return -EINVAL;
	ret = update(v->base + RCD_CTRL, RCD_FULL_LVL | RCD_FORMAT,
		     FIELD_PREP(RCD_FULL_LVL, RCD_WATERMARK) | FIELD_PREP(RCD_FORMAT, VBC_DAT_L16));
	/* ap_vbc_ad_src_set(1, 48000) */
	ret = ret ?: update(v->base + SRC_CTRL, AP01_SRC_MODE, FIELD_PREP(AP01_SRC_MODE, SRC_MODE_48000));
	ret = ret ?: update(v->base + AUD_EN, RCD_SRC_EN, RCD_SRC_EN);
	dev_info(dai->dev, "AP01 capture params rcd_ctrl=%08x src_ctrl=%08x aud_en=%08x ret=%d\n",
		 readl(v->base + RCD_CTRL), readl(v->base + SRC_CTRL),
		 readl(v->base + AUD_EN), ret);
	return ret;
}

static int vbc_stop(struct roc1_mic_vbc *v)
{
	int ret = update(v->base + DMA_EN, AD01_EN, 0);
	int fifo = update(v->base + AUD_EN, RCD_FIFO_EN, 0);

	return ret ?: fifo;
}

static int vbc_trigger(struct snd_pcm_substream *s, int cmd, struct snd_soc_dai *dai)
{
	struct roc1_mic_vbc *v = dev_get_drvdata(dai->dev);
	int ret;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
		ret = v->check(v);
		if (ret)
			return ret;
		writel(readl(v->base + AUD_CLR) | RCD_CLEAR, v->base + AUD_CLR);
		ret = update(v->base + AUD_EN, RCD_FIFO_EN, RCD_FIFO_EN);
		ret = ret ?: update(v->base + DMA_EN, AD01_EN, AD01_EN);
		ret = ret ?: v->start(v);
		dev_info(dai->dev, "AP01 capture start rcd_ctrl=%08x aud_en=%08x dma_en=%08x sts=%08x/%08x ret=%d\n",
			 readl(v->base + RCD_CTRL), readl(v->base + AUD_EN),
			 readl(v->base + DMA_EN), readl(v->base + RCD0_STS),
			 readl(v->base + RCD1_STS), ret);
		if (ret)
			vbc_stop(v);
		return ret;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
		ret = vbc_stop(v);
		dev_info(dai->dev, "AP01 capture stop aud_en=%08x dma_en=%08x ret=%d\n",
			 readl(v->base + AUD_EN), readl(v->base + DMA_EN), ret);
		return ret;
	default:
		return -EINVAL;
	}
}

static void vbc_close(struct snd_pcm_substream *s, struct snd_soc_dai *dai)
{
	struct roc1_mic_vbc *v = dev_get_drvdata(dai->dev);

	v->close(v);
}

static const struct snd_soc_dai_ops vbc_ops = {
	.startup = vbc_open, .shutdown = vbc_close,
	.hw_params = vbc_params, .trigger = vbc_trigger,
};

static struct snd_soc_dai_driver vbc_dai = {
	.name = ROC1_MIC_VBC_DAI,
	.capture = {
		.stream_name = "AP01 Capture",
		.channels_min = 2, .channels_max = 2,
		.rates = SNDRV_PCM_RATE_48000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE,
	},
	.ops = &vbc_ops,
};

static const struct snd_soc_component_driver vbc_component = {
	.name = "roc1-mic-vbc",
};

int roc1_mic_vbc_register(struct device *dev, struct roc1_mic_vbc *v)
{
	if (!v || !v->base || !v->open || !v->check || !v->start || !v->close)
		return -EINVAL;
	dev_set_drvdata(dev, v);
	return devm_snd_soc_register_component(dev, &vbc_component, &vbc_dai, 1);
}
