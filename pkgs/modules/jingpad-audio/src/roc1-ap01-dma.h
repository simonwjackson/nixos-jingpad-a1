/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ROC1_AP01_DMA_H
#define ROC1_AP01_DMA_H

#include <linux/dmaengine.h>

#define ROC1_LANE_PERIOD	320 /* 160 frames of S16, single lane */
#define ROC1_PERIODS		16 /* 53 ms ring: tolerate initrd scheduling */

struct roc1_lane {
	void *cpu;
	dma_addr_t bus;
};

/* A lane belongs to one channel from allocation to synchronized release.
 * Samples occupy the first ROC1_PERIODS * ROC1_LANE_PERIOD bytes, planar.
 */
int roc1_lane_alloc(struct dma_chan *chan, struct roc1_lane *lane);
struct dma_async_tx_descriptor *roc1_lane_prepare(struct dma_chan *chan,
				struct roc1_lane *lane, unsigned int index);
int roc1_lanes_stop(struct dma_chan *left, struct dma_chan *right);
void roc1_lane_free(struct dma_chan *chan, struct roc1_lane *lane);
#endif
