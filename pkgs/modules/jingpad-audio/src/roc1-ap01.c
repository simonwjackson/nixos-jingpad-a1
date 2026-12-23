// SPDX-License-Identifier: GPL-2.0-only
/* Normal stereo playback only. Register layout/sequence from UBports
 * sound/soc/sprd/dai/vbc/v4/{vbc-dai,vbc-phy-v4,sprd-fe-dai}.c.
 */
#include <linux/bitfield.h>
#include <linux/dmaengine.h>
#include <sound/soc.h>
#include "sprd-pcm-dma.h"
#include "roc1-ap01.h"

#define PLY_CTRL	0x20
#define EMPTY_LEVEL	GENMASK(7, 0)
#define FORMAT		GENMASK(10, 9)
#define AUD_EN		0x2c
#define FIFO_EN		GENMASK(9, 8)
#define AUD_CLR		0x30
#define PLY_CLEAR	BIT(2)
#define DMA_EN		0x50
#define DA01_EN		GENMASK(1, 0)

static const struct sprd_pcm_dma_params ap01_dma = {
	.dev_phys = { 0x01480000, 0x01480004 }, /* FIFO bus aliases, not DDR */
	.datawidth = { DMA_SLAVE_BUSWIDTH_2_BYTES, DMA_SLAVE_BUSWIDTH_2_BYTES },
	.fragment_len = { 160, 160 }, /* 80 S16 samples per lane */
	.chan_name = { "normal_p_l", "normal_p_r" },
};

/* Access is exclusive to one AP01 playback stream; preserve AP23/capture. */
static int update(void __iomem *reg, u32 mask, u32 bits)
{
	writel((readl(reg) & ~mask) | bits, reg);
	return (readl(reg) & mask) == bits ? 0 : -EIO;
}

static int ap_open(struct snd_pcm_substream *s, struct snd_soc_dai *dai)
{
	struct roc1_ap01 *ap = dev_get_drvdata(dai->dev);

	if (!s->pcm->nonatomic)
		return -EINVAL;
	return ap->open(ap);
}

static int ap_params(struct snd_pcm_substream *s, struct snd_pcm_hw_params *p,
		     struct snd_soc_dai *dai)
{
	struct roc1_ap01 *ap = dev_get_drvdata(dai->dev);

	snd_soc_dai_set_dma_data(dai, s, (void *)&ap01_dma);
	return update(ap->base + PLY_CTRL, FORMAT | EMPTY_LEVEL,
		      FIELD_PREP(FORMAT, 3) | FIELD_PREP(EMPTY_LEVEL, 160));
}

static int ap_stop(struct roc1_ap01 *ap)
{
	int ret = update(ap->base + DMA_EN, DA01_EN, 0);
	int fifo = update(ap->base + AUD_EN, FIFO_EN, 0);

	return ret ? ret : fifo;
}

static int ap_trigger(struct snd_pcm_substream *s, int cmd,
		      struct snd_soc_dai *dai)
{
	struct roc1_ap01 *ap = dev_get_drvdata(dai->dev);
	int ret;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
		ret = ap->check ? ap->check(ap) : 0;
		if (ret)
			return ret;
		/* vbc-phy-v4.c ap_vbc_fifo_clear: read-modify-write. */
		writel(readl(ap->base + AUD_CLR) | PLY_CLEAR, ap->base + AUD_CLR);
		writel(0, ap->base);
		writel(0, ap->base + 4);
		ret = update(ap->base + AUD_EN, FIFO_EN, FIFO_EN);
		if (!ret)
			ret = update(ap->base + DMA_EN, DA01_EN, DA01_EN);
		if (!ret)
			ret = ap->start(ap);
		dev_info(dai->dev, "AP01 start ply_ctrl=%08x aud_en=%08x dma_en=%08x ret=%d\n",
			 readl(ap->base + PLY_CTRL), readl(ap->base + AUD_EN),
			 readl(ap->base + DMA_EN), ret);
		if (ret)
			ap_stop(ap);
		return ret;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
		ret = ap_stop(ap);
		dev_info(dai->dev, "AP01 stop aud_en=%08x dma_en=%08x ret=%d\n",
			 readl(ap->base + AUD_EN), readl(ap->base + DMA_EN), ret);
		return ret;
	default:
		return -EINVAL;
	}
}

static void ap_close(struct snd_pcm_substream *s, struct snd_soc_dai *dai)
{
	struct roc1_ap01 *ap = dev_get_drvdata(dai->dev);

	ap->close(ap);
}

static const struct snd_soc_dai_ops ap_ops = {
	.startup = ap_open, .shutdown = ap_close,
	.hw_params = ap_params, .trigger = ap_trigger,
};

static struct snd_soc_dai_driver ap_dai = {
	.name = "roc1-normal-ap01",
	.playback = {
		.stream_name = "AP01 Playback",
		.channels_min = 2, .channels_max = 2,
		.rates = SNDRV_PCM_RATE_48000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE,
	},
	.ops = &ap_ops,
};

static const struct snd_soc_component_driver ap_component = {
	.name = "roc1-ap01",
};

/* Called on a dedicated VBC device, never on an unowned kexec handoff. */
int roc1_ap01_register(struct device *dev, struct roc1_ap01 *ap)
{
	if (!ap || !ap->base || !ap->open || !ap->start || !ap->close)
		return -EINVAL;
	dev_set_drvdata(dev, ap);
	return devm_snd_soc_register_component(dev, &ap_component, &ap_dai, 1);
}
