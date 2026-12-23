/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ROC1_MIC_H
#define ROC1_MIC_H
#include <linux/io.h>
#include "roc1-silence.h"	/* struct roc1_sc2730_cfg, roc1_sc2730_cp_short_check */

struct device;
struct dma_chan;

/* The scene owner holds the AGDSP access reference from the grant to the
 * checked teardown. open sends STARTUP (capture), start the HW_TRIGGER,
 * check verifies the codec capture route before any FIFO or request enable,
 * close reads the VBC state and sends SHUTDOWN.
 */
struct roc1_mic_vbc {
	void __iomem *base;
	int (*open)(struct roc1_mic_vbc *v);
	int (*check)(struct roc1_mic_vbc *v);
	int (*start)(struct roc1_mic_vbc *v);
	void (*close)(struct roc1_mic_vbc *v);
};

int roc1_mic_vbc_register(struct device *dev, struct roc1_mic_vbc *v);
int roc1_mic_pcm_register(struct device *dev, struct dma_chan *left, struct dma_chan *right);
/* Closed, stopped, nothing pinned, rings zeroed and read back zero. */
bool roc1_mic_pcm_idle(struct device *dev);

int roc1_sc2730_adc_register(struct device *dev, const struct roc1_sc2730_cfg *cfg);
/* Before START: the powered capture route; 0 or -EIO. */
int roc1_sc2730_adc_route_check(struct device *dev);
/* After close: every capture-path bit off, playback path off; 0 or -EIO. */
int roc1_sc2730_adc_idle_check(struct device *dev);

#define ROC1_MIC_CODEC_DAI	"roc1-sc2730-ap01-c"
#define ROC1_MIC_VBC_DAI	"roc1-normal-ap01-c"
#define ROC1_MIC_STREAM		"AP01 Mic"
/* Bounded capture: 2 s at 48 kHz. */
#define ROC1_MIC_FRAMES		96000
#endif
