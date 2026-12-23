/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ROC1_AP01_H
#define ROC1_AP01_H

#include <linux/io.h>

struct device;
/* The scene owner must hold a live AGDSP access reference from open to
 * close. Use a nonatomic PCM: scene transactions can sleep. Keep mute and
 * both PA resets asserted across all ops, including failed startup.
 */
struct roc1_ap01 {
	void __iomem *base;
	int (*open)(struct roc1_ap01 *ap);
	int (*start)(struct roc1_ap01 *ap);
	/* Optional. Runs at START before any FIFO or request enable. */
	int (*check)(struct roc1_ap01 *ap);
	void (*close)(struct roc1_ap01 *ap);
};

int roc1_ap01_register(struct device *dev, struct roc1_ap01 *ap);
struct regmap;
int roc1_sc2730_register(struct device *dev, struct regmap *adi, void __iomem *dig);
int roc1_sc2730_silent_route(struct regmap *adi);
int roc1_ap01_card_register(struct device *dev, struct device *vbc,
			    struct device *codec, struct device *pcm);
struct dma_chan;
int roc1_ap01_pcm_register(struct device *dev, struct dma_chan *left, struct dma_chan *right);
bool roc1_ap01_pcm_idle(struct device *dev);
#endif
