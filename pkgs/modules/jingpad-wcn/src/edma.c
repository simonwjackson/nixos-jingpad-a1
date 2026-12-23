// SPDX-License-Identifier: GPL-2.0-only
/* Host-owned part of sprdwcn/pcie/edma_engine.c:dscr_ring_init.
 * Only WLAN command channels. No CPU pointers in device-visible memory.
 */
#include <linux/dma-mapping.h>
#include <linux/pci.h>
#include "edma.h"

/* if_sc2355.c:pcie_hif_ops uses 10 usable descriptors on ports 4/7. */
#define RING_COUNT 11
struct wcn_desc {
	__le32 len, high, next_tx, next_rx, source, dest;
	__le32 reserved[6]; /* vendor ARM64 software links, preserve stride */
};
static_assert(sizeof(struct wcn_desc) == 48);

struct wcn_ring {
	struct wcn_desc *desc;
	dma_addr_t base;
};

struct wcn_control {
	struct wcn_ring tx, rx;
};

static int init_ring(struct device *dev, struct wcn_ring *ring, bool tx)
{
	const size_t bytes = RING_COUNT * sizeof(*ring->desc);
	unsigned int i;

	ring->desc = dmam_alloc_coherent(dev, bytes, &ring->base, GFP_KERNEL);
	if (!ring->desc)
		return -ENOMEM;
	if (ring->base > DMA_BIT_MASK(33) - bytes + 1)
		return -ERANGE;
	for (i = 0; i < RING_COUNT; i++) {
		struct wcn_desc *d = &ring->desc[i];
		dma_addr_t next = ring->base + sizeof(*d) * ((i + 1) % RING_COUNT);
		u32 high = 0x80 | upper_32_bits(next);

		/* EP outbound 0x80/0x81 -> PCI DMA bus banks 0/1. */
		if (tx)
			d->next_tx = cpu_to_le32(lower_32_bits(next));
		else
			d->next_rx = cpu_to_le32(lower_32_bits(next));
		d->high = cpu_to_le32(high << (tx ? 16 : 24));
	}
	ring->desc[0].len = cpu_to_le32(tx ? BIT(28) : BIT(25)); /* EOF / pause */
	return 0;
}

int wcn_edma_prepare(struct pci_dev *pdev)
{
	struct device *dev = &pdev->dev;
	struct wcn_control *ctl;
	int ret;

	/* Vector index 2*channel+1 reaches 23 for WLAN RX addr channel 11.
	 * A capability count does not establish allocation or IRQ delivery.
	 */
	ret = pci_msi_vec_count(pdev);
	if (ret < 32)
		return ret < 0 ? ret : -ENOSPC;
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(33));
	if (ret)
		return ret;
	ctl = devm_kzalloc(dev, sizeof(*ctl), GFP_KERNEL);
	if (!ctl)
		return -ENOMEM;
	ret = init_ring(dev, &ctl->tx, true);
	if (ret)
		return ret;
	ret = init_ring(dev, &ctl->rx, false);
	if (ret)
		return ret;
	pci_set_drvdata(pdev, ctl);
	dev_info(dev, "command rings allocated, not published to eDMA\n");
	return 0;
}
