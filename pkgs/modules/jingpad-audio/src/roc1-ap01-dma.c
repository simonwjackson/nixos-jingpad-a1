// SPDX-License-Identifier: GPL-2.0-only
/* ROC1 normal playback, vendor one-stage DDR path. No imported SG tables,
 * IOVAs, or translations of descriptor pointers. Private AGCP DMA device.
 */
#include <linux/dma-mapping.h>
#include <linux/dma/sprd-dma.h>
#include <linux/of_address.h>
#include "roc1-ap01-dma.h"

#define SAMPLES		(ROC1_PERIODS * ROC1_LANE_PERIOD)
#define DESC_BYTES	64 /* sizeof(struct sprd_dma_chn_hw) on 7.3.6 */
#define ALLOCATION	(SAMPLES + ROC1_PERIODS * DESC_BYTES)
#define POOL_START	0x87400000
#define POOL_END	0x87700000

int roc1_lane_alloc(struct dma_chan *chan, struct roc1_lane *lane)
{
	struct device *dev = dmaengine_get_dma_device(chan);
	struct resource reg;

	if (lane->cpu || device_iommu_mapped(dev) ||
	    of_address_to_resource(dev_of_node(dev), 0, &reg) ||
	    reg.start != 0x33580000 || !dev->dma_mem)
		return -EINVAL;
	lane->cpu = dma_alloc_coherent(dev, ALLOCATION, &lane->bus, GFP_KERNEL);
	if (!lane->cpu)
		return -ENOMEM;
	if (lane->bus < POOL_START || lane->bus > POOL_END - ALLOCATION ||
	    !IS_ALIGNED(lane->bus, DESC_BYTES)) {
		roc1_lane_free(chan, lane);
		return -ERANGE;
	}
	memset(lane->cpu, 0, ALLOCATION);
	return 0;
}

/* Descriptor remains owned by dmaengine once submitted. Only arm after
 * BOTH lanes have valid cookies and AP/DSP/codec startup is complete.
 */
struct dma_async_tx_descriptor *roc1_lane_prepare(struct dma_chan *chan,
				struct roc1_lane *lane, unsigned int index)
{
	struct sprd_dma_linklist link = {};
	struct dma_slave_config cfg = {};
	struct scatterlist sg[ROC1_PERIODS];
	struct dma_async_tx_descriptor *desc;
	unsigned long flags;
	int i, ret;

	if (!lane->cpu || index > 1)
		return ERR_PTR(-EINVAL);
	cfg.direction = DMA_MEM_TO_DEV;
	cfg.dst_addr = 0x01480000 + 4 * index;
	cfg.src_addr_width = DMA_SLAVE_BUSWIDTH_2_BYTES;
	cfg.dst_addr_width = DMA_SLAVE_BUSWIDTH_2_BYTES;
	cfg.src_maxburst = 160; /* sprd-dma writes byte count to frg_len */
	ret = dmaengine_slave_config(chan, &cfg);
	if (ret)
		return ERR_PTR(ret);
	sg_init_table(sg, ARRAY_SIZE(sg));
	for (i = 0; i < ARRAY_SIZE(sg); i++) {
		sg_dma_address(&sg[i]) = lane->bus + i * ROC1_LANE_PERIOD;
		sg_dma_len(&sg[i]) = ROC1_LANE_PERIOD;
	}
	link.virt_addr = (unsigned long)lane->cpu + SAMPLES;
	link.phy_addr = lane->bus + SAMPLES;
	flags = SPRD_DMA_FLAGS(SPRD_DMA_CHN_MODE_NONE, SPRD_DMA_NO_TRG,
			       SPRD_DMA_FRAG_REQ, SPRD_DMA_TRANS_INT);
	desc = chan->device->device_prep_slave_sg(chan, sg, ARRAY_SIZE(sg),
						  DMA_MEM_TO_DEV, flags, &link);
	return desc ?: ERR_PTR(-ENOMEM);
}

/* Requests already gated; caller excludes new submissions. A failure pins
 * BOTH channels and their allocations until the bounded test resets.
 */
int roc1_lanes_stop(struct dma_chan *left, struct dma_chan *right)
{
	int a, b;

	if (!left || !right || left == right ||
	    !left->device->device_synchronize || !right->device->device_synchronize)
		return -EINVAL;
	a = dmaengine_terminate_async(left);
	b = dmaengine_terminate_async(right);
	if (!a)
		dmaengine_synchronize(left);
	if (!b)
		dmaengine_synchronize(right);
	return a ?: b;
}

void roc1_lane_free(struct dma_chan *chan, struct roc1_lane *lane)
{
	dma_free_coherent(dmaengine_get_dma_device(chan), ALLOCATION, lane->cpu,
			  lane->bus);
	lane->cpu = NULL;
}
