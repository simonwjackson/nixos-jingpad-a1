// SPDX-License-Identifier: GPL-2.0-only
/* SC2355 two-link mode, edma_engine.c. One outstanding command on ports
 * 0 and 1; the daily packet ports 2 to 4 are rings (wcn_ring_*). No
 * streaming DMA maps, no software pointers in EP-visible memory.
 */
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/iopoll.h>
#include "transport.h"
#include "addr-list.h"

#define PAUSE 0x160000
#define CHANNEL(n) (0x161000 + 0x40 * (n))
#define IRQ_TX_COMPLETE BIT(1)
#define IRQ_RX_POP BIT(2)
#define IRQ_RX_PUSH BIT(3)
#define DONE BIT(24)
#define DESC_PAUSE BIT(25)
#define DESC_RX_INTR BIT(27)
#define DESC_EOF BIT(28)
/* Descriptors per ring: cdba942 if_sc2355.c pcie_hif_ops pool_size plus
 * the one edma_engine.c dscr_ring_init adds. Ports 0 and 1 (channels 4
 * and 7, pool 10) and the BT channels; port 2 (channel 10, pool 300);
 * ports 3 and 4 (channels 9 and 11, pool 100).
 */
#define SLOT_COUNT 11
#define TX_RING_SLOTS 301
#define RX_RING_SLOTS 101
#define ARENA_BYTES SZ_128K
struct desc {
	__le32 len, high, next_tx, next_rx, src, dst, pad[6];
};
static_assert(sizeof(struct desc) == 48);
struct arena {
	struct desc ring[2][SLOT_COUNT];
	u8 tx[WCN_TX_MAX] __aligned(64);
	/* RX capacity is implicit: the CP supplies a 16-bit length. */
	u8 rx[65536] __aligned(64);
};
static_assert(sizeof(struct arena) <= ARENA_BYTES);
/* Stage 5, and each stage-8 WLAN open (owners.h WCN_WLAN_SLOT). One
 * bounded outbound aperture for all published addresses. RX messages on
 * ports 3 and 4 are SPRDWL_MAX_DATA_RXLEN buffers, one per ring slot
 * (cdba942 sprdwl_rx_data_push); address lists are WCN_LIST_BYTES each.
 */
#define PACKET_ARENA_BYTES SZ_2M
struct packet_arena {
	struct arena cmd;
	struct desc tx_ring[TX_RING_SLOTS];
	struct desc rx_ring[2][RX_RING_SLOTS];
	u8 list[WCN_LISTS][WCN_LIST_BYTES] __aligned(64);
	u8 msg[2][RX_RING_SLOTS][WCN_RX_STRIDE] __aligned(64);
	u8 tx[TX_SLOTS][WCN_TX_STRIDE] __aligned(64);
	u8 rx[RX_SLOTS][WCN_RX_STRIDE] __aligned(64);
};
static_assert(sizeof(struct packet_arena) <= PACKET_ARENA_BYTES);
static_assert(3 + 5 * RX_BATCH <= WCN_LIST_BYTES &&
	      7 + 5 * WCN_LIST_ADDRS <= WCN_LIST_BYTES);
static const unsigned int channel[] = { 4, 7, 10, 9, 11 };
static bool inbound(unsigned int i)
{
	return i == 1 || i >= 3;
}
static unsigned int ring_size(unsigned int i)
{
	return i < 2 ? SLOT_COUNT : i == 2 ? TX_RING_SLOTS : RX_RING_SLOTS;
}
struct endpoint {
	void __iomem *ch;
	struct completion done;
	u32 enable, cp_mask, ack_before, ack_after;
	atomic_t count;
	int irq;
	unsigned int vector;
	struct workqueue_struct *rx_wq;
	struct work_struct *rx_work;
	/* Daily: a ring port keeps its cause enabled (wcn_ring_start);
	 * NOTIFY runs in the IRQ handler of a ring or a notified port.
	 */
	bool ring;
	void (*notify)(void *arg);
	void *notify_arg;
};
struct wcn_transport {
	struct pci_dev *p;
	struct arena *a;
	dma_addr_t dma;
	struct endpoint ep[5];
	/* Per port: the head descriptor (next to complete), the tail (next
	 * to post), descriptors posted and not taken, the slot last taken.
	 */
	unsigned int slot[5], tail[5], posted[5], taken[5];
	struct packet_arena *packets;
	/* rx_armed: wcn_rx_discard left the port 1 buffer posted for the
	 * next wcn_exchange.
	 */
	bool trace_ini, shared, rx_armed;
	void __iomem *regs;
};

static int pause_dma(void __iomem *regs, bool pause)
{
	u32 v = readl(regs + PAUSE);

	if (v == ~0U)
		return -EIO;
	writel(pause ? v | BIT(0) : v & ~BIT(0), regs + PAUSE);
	return readl_poll_timeout(regs + PAUSE, v,
				  v != ~0U && !!(v & BIT(2)) == pause, 10,
				  10000);
}

/* Only while CP held, before it installs its half of the descriptors. */
int wcn_edma_reset(void __iomem *regs)
{
	u32 v = readl(regs + 0x130004);
	int i, off;

	if (v == ~0U)
		return -EIO;
	writel(v | BIT(7), regs + 0x130004);
	if (pause_dma(regs, true))
		return -EIO;
	for (i = 0; i < 16; i++) {
		void __iomem *ch = regs + CHANNEL(i);

		writel(0, ch + 12);
		writel(0x1f000000, ch);
		for (off = 16; off <= 36; off += 4) {
			writel(0, ch + off);
			if (readl(ch + off))
				return -EIO;
		}
		if ((readl(ch + 12) & 1) || (readl(ch) & 31))
			return -EBUSY;
	}
	return pause_dma(regs, false);
}

static int outbound(void __iomem *atu, int bank, dma_addr_t base, size_t bytes)
{
	void __iomem *r = atu + 0x10000 + bank * 0x200;
	u32 low = lower_32_bits(base);
	u32 values[] = { 0, 0, low, 0x80 + bank, low + bytes - 1, low, bank };
	int i;

	writel(0, r + 4);
	if (readl(r + 4))
		return -EIO;
	if (bank != upper_32_bits(base))
		return 0;
	for (i = 0; i < ARRAY_SIZE(values); i++) {
		writel(values[i], r + 4 * i);
		if (readl(r + 4 * i) != values[i])
			return -EIO;
	}
	writel(BIT(31), r + 4);
	return readl(r + 4) == BIT(31) ? 0 : -EIO;
}

/* Ports 0 and 1: disable and W1C this one cause, re-armed by the next
 * post. Ring ports (daily): as cdba942's e81d25a4 msi_irq_handle, W1C
 * the cause and keep the enables, so a completion that races the clear
 * raises its own MSI; the owner reads the ring, not this signal.
 */
static irqreturn_t cmd_irq(int irq, void *cookie)
{
	struct endpoint *e = cookie;
	u32 status = readl(e->ch);
	void (*notify)(void *arg);
	struct work_struct *rx_work;

	if (READ_ONCE(e->ring)) {
		if (status == ~0U)
			return IRQ_HANDLED;
		writel((status & (e->cp_mask | e->enable)) | (e->enable << 24),
		       e->ch);
		atomic_inc(&e->count);
	} else {
		writel((status & e->cp_mask) | (e->enable << 24), e->ch);
		WRITE_ONCE(e->ack_before, status);
		WRITE_ONCE(e->ack_after, readl(e->ch));
		if (status == ~0U || !(status & (e->enable << 16)))
			return IRQ_HANDLED;
		atomic_inc(&e->count);
		complete(&e->done);
		rx_work = READ_ONCE(e->rx_work);
		if (rx_work) {
			smp_rmb();
			queue_work(READ_ONCE(e->rx_wq), rx_work);
		}
	}
	notify = READ_ONCE(e->notify);
	if (notify) {
		smp_rmb();
		notify(READ_ONCE(e->notify_arg));
	}
	return IRQ_HANDLED;
}

static dma_addr_t bus(struct wcn_transport *t, void *ptr)
{
	return t->dma + ((u8 *)ptr - (u8 *)t->a);
}

static u32 tag(dma_addr_t addr)
{
	return 0x80 | upper_32_bits(addr);
}

static struct desc *ring(struct wcn_transport *t, int i)
{
	return i < 2 ? t->a->ring[i] : i == 2 ? t->packets->tx_ring :
		t->packets->rx_ring[i - 3];
}

/* The buffer a post of port I at ring slot K uses. */
static u8 *post_buf(struct wcn_transport *t, int i, unsigned int k)
{
	switch (i) {
	case 0:
		return t->a->tx;
	case 1:
		return t->a->rx;
	case 2:
		return t->packets->list[0];
	default:
		return t->packets->msg[i - 3][k];
	}
}
/* Ports 3 and 4: the message of the slot last reaped or taken. */
u8 *wcn_buf(struct wcn_transport *t, int i)
{
	return post_buf(t, i, t->taken[i]);
}
u8 *wcn_packet(struct wcn_transport *t, bool rx, int slot, u64 *addr)
{
	u8 *p = rx ? t->packets->rx[slot] : t->packets->tx[slot];
	*addr = bus(t, p) | BIT_ULL(39);
	return p;
}
u8 *wcn_list(struct wcn_transport *t, unsigned int k)
{
	return t->packets->list[k];
}
void wcn_post(struct wcn_transport *t, int i, size_t len)
{
	bool rx = inbound(i);
	struct endpoint *e = &t->ep[i];
	unsigned int size = ring_size(i);
	struct desc *d = ring(t, i) + t->slot[i];
	dma_addr_t next = bus(t, ring(t, i) + (t->slot[i] + 1) % size);
	dma_addr_t buf = bus(t, post_buf(t, i, t->slot[i]));
	memset(d, 0, sizeof(*d));
	d->src = cpu_to_le32(rx ? 0x10b000 : lower_32_bits(buf));
	d->dst = cpu_to_le32(rx ? lower_32_bits(buf) : 0x10b000);
	if (rx)
		d->next_rx = cpu_to_le32(lower_32_bits(next));
	else
		d->next_tx = cpu_to_le32(lower_32_bits(next));
	d->high = cpu_to_le32((tag(next) << (rx ? 24 : 16)) |
			      (tag(buf) << (rx ? 8 : 0)));
	d->len = cpu_to_le32(rx ? DESC_PAUSE | DESC_RX_INTR : DESC_EOF | len);
	reinit_completion(&e->done);
	dma_wmb();
	writel((readl(e->ch) & e->cp_mask) | e->enable, e->ch);
	if (!rx)
		writel(readl(e->ch + 12) | 1, e->ch + 12);
	writel(1, e->ch + (rx ? 8 : 4));
}
/* Nonblocking poll (MS 0: -EAGAIN) or a wait of up to MS ms (-ETIMEDOUT;
 * LOG: with the MSI timeout line). Only the station worker/command owner
 * posts or reaps a channel; IRQ handlers only signal descriptor completion.
 */
static int reap(struct wcn_transport *t, int i, unsigned int ms, bool log)
{
	bool rx = inbound(i);
	struct endpoint *e = &t->ep[i];
	unsigned int size = ring_size(i);
	struct desc *d = ring(t, i) + t->slot[i];
	dma_addr_t next = bus(t, ring(t, i) + (t->slot[i] + 1) % size);
	u32 flags;
	if (ms) {
		if (!wait_for_completion_timeout(&e->done,
						 msecs_to_jiffies(ms))) {
			if (log)
				dev_err(&t->p->dev, "MSI %u timeout: int=%08x cfg=%08x high=%08x txnext=%08x rxnext=%08x slotlen=%08x expected_next=%pad\n",
					e->vector, readl(e->ch), readl(e->ch + 12),
					readl(e->ch + 20), readl(e->ch + 24), readl(e->ch + 28),
					le32_to_cpu(READ_ONCE(d->len)), &next);
			return -ETIMEDOUT;
		}
	} else if (!try_wait_for_completion(&e->done))
		return -EAGAIN;
	flags = le32_to_cpu(READ_ONCE(d->len));
	if (!(flags & DONE) ||
	    readl(e->ch + (rx ? 28 : 24)) != lower_32_bits(next) ||
	    ((readl(e->ch + 20) >> (rx ? 24 : 16)) & 255) != tag(next))
		return -EPROTO;
	dma_rmb();
	t->taken[i] = t->slot[i];
	t->slot[i] = (t->slot[i] + 1) % size;
	return flags & 0xffff;
}
int wcn_reap(struct wcn_transport *t, int i, bool wait)
{
	return reap(t, i, wait ? 800 : 0, true);
}
int wcn_reap_within(struct wcn_transport *t, int i, unsigned int ms)
{
	return reap(t, i, ms, false);
}

/* Daily rings. The owner of port I
 * (the station's NAPI context) posts and takes; nothing is posted on it
 * through wcn_post any more. Like edma_chn_init, the cause stays enabled.
 */
void wcn_ring_start(struct wcn_transport *t, int i, void (*notify)(void *arg),
		    void *arg)
{
	struct endpoint *e = &t->ep[i];

	t->tail[i] = t->slot[i];
	t->posted[i] = 0;
	WRITE_ONCE(e->notify_arg, arg);
	smp_wmb();
	WRITE_ONCE(e->notify, notify);
	WRITE_ONCE(e->ring, true);
	writel((readl(e->ch) & e->cp_mask) | e->enable | (e->enable << 24),
	       e->ch);
}
/* Ports 0 and 1 keep their completion; NOTIFY runs after it (daily: the
 * station worker for port 1). NULL detaches it.
 */
void wcn_port_notify(struct wcn_transport *t, int i, void (*notify)(void *arg),
		     void *arg)
{
	struct endpoint *e = &t->ep[i];

	if (notify) {
		WRITE_ONCE(e->notify_arg, arg);
		smp_wmb();
	}
	WRITE_ONCE(e->notify, notify);
	if (!notify)
		synchronize_irq(e->irq);
}
/* Detach the owner; the ring stays posted (the arena slot is not reused). */
void wcn_ring_stop(struct wcn_transport *t, int i)
{
	struct endpoint *e = &t->ep[i];

	WRITE_ONCE(e->notify, NULL);
	WRITE_ONCE(e->ring, false);
	writel((readl(e->ch) & e->cp_mask) | (e->enable << 24), e->ch);
	synchronize_irq(e->irq);
}
unsigned int wcn_ring_posted(struct wcn_transport *t, int i)
{
	return t->posted[i];
}
unsigned int wcn_ring_room(struct wcn_transport *t, int i)
{
	return ring_size(i) - 1 - t->posted[i];
}
int wcn_irq_count(struct wcn_transport *t, int i)
{
	return atomic_read(&t->ep[i].count);
}
/* Descriptors at the head that are finished: the engine's next pointer
 * has passed them (edma_engine.c edma_pop_link pops up to it) and their
 * DONE bit is set; a pointer outside the ring or past the posted tail is
 * -EPROTO. One MMIO read pair per call.
 */
int wcn_ring_ready(struct wcn_transport *t, int i)
{
	struct endpoint *e = &t->ep[i];
	bool rx = inbound(i);
	unsigned int size = ring_size(i), head = t->slot[i], n = 0, done;
	struct desc *r = ring(t, i);
	dma_addr_t base = bus(t, r);
	u32 hw, high, off;

	if (!t->posted[i])
		return 0;
	hw = readl(e->ch + (rx ? 28 : 24));
	high = readl(e->ch + 20);
	if (hw == ~0U || high == ~0U)
		return -EIO;
	off = hw - lower_32_bits(base);
	if (off % sizeof(struct desc) || off / sizeof(struct desc) >= size ||
	    ((high >> (rx ? 24 : 16)) & 255) != tag(base))
		return -EPROTO;
	done = (off / sizeof(struct desc) + size - head) % size;
	if (done > t->posted[i])
		return -EPROTO;
	while (n < done &&
	       (le32_to_cpu(READ_ONCE(r[(head + n) % size].len)) & DONE))
		n++;
	if (n)
		dma_rmb();
	return n;
}
/* Take the head descriptor that wcn_ring_ready counted: its ring slot,
 * and in *LEN the transferred length. Ports 3 and 4: the message is
 * wcn_ring_buf(t, i, slot) until that slot is posted again.
 */
unsigned int wcn_ring_take(struct wcn_transport *t, int i, unsigned int *len)
{
	unsigned int k = t->slot[i];
	struct desc *d = ring(t, i) + k;

	*len = le32_to_cpu(READ_ONCE(d->len)) & 0xffff;
	WRITE_ONCE(d->len, 0);
	t->taken[i] = k;
	t->slot[i] = (k + 1) % ring_size(i);
	t->posted[i]--;
	return k;
}
u8 *wcn_ring_buf(struct wcn_transport *t, int i, unsigned int slot)
{
	return post_buf(t, i, slot);
}
/* Post N empty RX descriptors at the tail of port 3 or 4, each with the
 * message buffer of its slot, then one RX request (edma_push_link): the
 * last carries pause (as cdba942); each carries rx_intr, as every
 * descriptor the single-post path ever gave the CP did.
 */
int wcn_ring_rx_post(struct wcn_transport *t, int i, unsigned int n)
{
	struct endpoint *e = &t->ep[i];
	unsigned int size = ring_size(i), k;
	struct desc *r = ring(t, i);

	if (i < 3 || !n || n > wcn_ring_room(t, i))
		return -ENOSPC;
	for (k = 0; k < n; k++) {
		unsigned int s = t->tail[i];
		struct desc *d = r + s;
		dma_addr_t next = bus(t, r + (s + 1) % size);
		dma_addr_t buf = bus(t, post_buf(t, i, s));

		memset(d, 0, sizeof(*d));
		d->src = cpu_to_le32(0x10b000);
		d->dst = cpu_to_le32(lower_32_bits(buf));
		d->next_rx = cpu_to_le32(lower_32_bits(next));
		d->high = cpu_to_le32(tag(next) << 24 | tag(buf) << 8);
		d->len = cpu_to_le32(DESC_RX_INTR |
				     (k == n - 1 ? DESC_PAUSE : 0));
		t->tail[i] = (s + 1) % size;
	}
	t->posted[i] += n;
	dma_wmb();
	writel(1, e->ch + 8);
	return 0;
}
/* Post N address lists on port 2 as one chain (edma_push_link): list
 * LIST[k] of LEN[k] bytes, end of frame on the last, then one TX request.
 */
int wcn_ring_tx_post(struct wcn_transport *t, int i, const unsigned char *list,
		     const unsigned short *len, unsigned int n)
{
	struct endpoint *e = &t->ep[i];
	unsigned int size = ring_size(i), k;
	struct desc *r = ring(t, i);

	if (i != 2 || !n || n > wcn_ring_room(t, i))
		return -ENOSPC;
	for (k = 0; k < n; k++) {
		unsigned int s = t->tail[i];
		struct desc *d = r + s;
		dma_addr_t next = bus(t, r + (s + 1) % size);
		dma_addr_t buf;

		if (list[k] >= WCN_LISTS || !len[k] || len[k] > WCN_LIST_BYTES)
			return -EINVAL;
		buf = bus(t, t->packets->list[list[k]]);
		memset(d, 0, sizeof(*d));
		d->src = cpu_to_le32(lower_32_bits(buf));
		d->dst = cpu_to_le32(0x10b000);
		d->next_tx = cpu_to_le32(lower_32_bits(next));
		d->high = cpu_to_le32(tag(next) << 16 | tag(buf));
		d->len = cpu_to_le32(len[k] | (k == n - 1 ? DESC_EOF : 0));
		t->tail[i] = (s + 1) % size;
		t->posted[i]++;
	}
	dma_wmb();
	writel(readl(e->ch + 12) | 1, e->ch + 12);
	writel(1, e->ch + 4);
	return 0;
}
/* One line of the channel registers and the head descriptor (the
 * e81d25a4 edma_dump_chn_reg of a slow channel-10 list). No buffer bytes.
 */
void wcn_ring_log(struct wcn_transport *t, int i, const char *what)
{
	struct endpoint *e = &t->ep[i];

	dev_info(&t->p->dev, "%s: ch%u int=%08x cfg=%08x high=%08x txnext=%08x rxnext=%08x head=%u len=%08x posted=%u irqs=%d\n",
		 what, channel[i], readl(e->ch), readl(e->ch + 12),
		 readl(e->ch + 20), readl(e->ch + 24), readl(e->ch + 28),
		 t->slot[i], le32_to_cpu(READ_ONCE(ring(t, i)[t->slot[i]].len)),
		 t->posted[i], atomic_read(&e->count));
}
/* Non-consuming sample under station lock. IRQ counters can advance during it. */
void wcn_txc_snapshot(struct wcn_transport *t)
{
	int i;

	for (i = 1; i < ARRAY_SIZE(t->ep); i++) {
		struct endpoint *e = &t->ep[i];
		u32 status;

		if (!inbound(i))
			continue;
		status = readl(e->ch);
		dev_info(&t->p->dev, "TXC sample ch%u slot=%u done=%u int=%08x irq-count=%d signaled=%d\n",
			 channel[i], t->slot[i], !!(le32_to_cpu(READ_ONCE(ring(t, i)[t->slot[i]].len)) & DONE),
			 status, atomic_read(&e->count), completion_done(&e->done));
	}
}
/* No command bodies or buffer contents in pstore. */
static void trace_cmd(struct wcn_transport *t, const char *when)
{
	int i;

	if (!t->trace_ini)
		return;
	for (i = 0; i < 2; i++) {
		struct endpoint *e = &t->ep[i];

		dev_info(&t->p->dev, "%s ch%u int=%08x cfg=%08x req=%x/%x next=%08x/%08x high=%08x last_irq=%08x/%08x\n",
			 when, channel[i], readl(e->ch), readl(e->ch + 12),
			 readl(e->ch + 4), readl(e->ch + 8), readl(e->ch + 24),
			 readl(e->ch + 28), readl(e->ch + 20),
			 READ_ONCE(e->ack_before), READ_ONCE(e->ack_after));
	}
}
int wcn_exchange(struct wcn_transport *t, const u8 *tx, size_t len,
		 const u8 **rx, size_t *received)
{
	int n;
	if (!!tx != !!len || len > WCN_TX_MAX)
		return -EMSGSIZE;
	trace_cmd(t, "before-post");
	if (t->rx_armed) {
		t->rx_armed = false;
	} else {
		memset(t->a->rx, 0, WCN_RX_MAX);
		wcn_post(t, 1, 0);
	}
	trace_cmd(t, "rx-posted");
	if (tx) {
		memcpy(t->a->tx, tx, len);
		wcn_post(t, 0, len);
		trace_cmd(t, "tx-posted");
		n = wcn_reap(t, 0, true);
		if (n < 0)
			return n;
	}
	n = wcn_reap(t, 1, true);
	trace_cmd(t, "rx-result");
	if (n < 0 || n > WCN_RX_MAX)
		return n < 0 ? n : -EMSGSIZE;
	*received = n;
	*rx = t->a->rx;
	return 0;
}

/* Port 1 before the first command of an open: post the receive buffer
 * and discard each message that completes within MS ms, at most MAX. The
 * buffer that times out stays posted (rx_armed) and the next wcn_exchange
 * uses it, so no descriptor is posted twice; after MAX messages nothing
 * stays posted. The number discarded, or the error.
 */
int wcn_rx_discard(struct wcn_transport *t, unsigned int ms, unsigned int max)
{
	unsigned int k;
	int n;

	if (t->rx_armed)
		return -EBUSY;
	for (k = 0; k < max; k++) {
		memset(t->a->rx, 0, WCN_RX_MAX);
		wcn_post(t, 1, 0);
		n = wcn_reap_within(t, 1, ms);
		if (n == -ETIMEDOUT) {
			t->rx_armed = true;
			return k;
		}
		if (n < 0)
			return n;
		if (k < 4)
			dev_info(&t->p->dev, "port 1 message %u discarded before the first command, n=%d header=%*ph\n",
				 k + 1, n, min(n, 12), t->a->rx);
	}
	return k;
}

void wcn_bt_rx_notify(struct wcn_transport *t, struct workqueue_struct *wq,
		      struct work_struct *work)
{
	if (work) {
		WRITE_ONCE(t->ep[1].rx_wq, wq);
		smp_wmb();
	}
	WRITE_ONCE(t->ep[1].rx_work, work);
	if (!work)
		synchronize_irq(t->ep[1].irq);
}

/* Gate only the owned channel enables. IRQ handlers remain core-owned;
 * a parked RX descriptor and its backing storage stay in the aperture.
 */
static int gate(struct wcn_transport *t, int channels, bool stop)
{
	int i;

	for (i = 0; i < channels; i++) {
		struct endpoint *e = &t->ep[i];
		u32 cfg = readl(e->ch + 12);

		if (cfg == ~0U)
			return -EIO;
		writel(stop ? cfg & ~1U : cfg | 1U, e->ch + 12);
		cfg = readl(e->ch + 12);
		if (cfg == ~0U || !!(cfg & 1) == stop)
			return -EIO;
		if (stop)
			synchronize_irq(e->irq);
	}
	return 0;
}

/* Stage 7 owns the whole aperture. Preserve an idle RX request over RF-off,
 * but allow no DMA until the next open; never reuse an uncertain arena.
 */
int wcn_bt_pause(struct wcn_transport *t, bool pause)
{
	u16 cmd, status;
	int ret;

	if (t->shared)
		return gate(t, 2, pause);
	if (!pause) {
		pci_set_master(t->p);
		if (pci_read_config_word(t->p, PCI_COMMAND, &cmd) || cmd == 0xffff ||
		    !(cmd & PCI_COMMAND_MASTER))
			return -EIO;
		return pause_dma(t->regs, false);
	}
	ret = pause_dma(t->regs, true);
	pci_clear_master(t->p);
	synchronize_irq(t->ep[0].irq);
	synchronize_irq(t->ep[1].irq);
	if (pci_read_config_word(t->p, PCI_COMMAND, &cmd) || cmd == 0xffff ||
	    (cmd & PCI_COMMAND_MASTER) || !pci_wait_for_pending_transaction(t->p) ||
	    pcie_capability_read_word(t->p, PCI_EXP_DEVSTA, &status) ||
	    (status & PCI_EXP_DEVSTA_TRPND))
		return -EIO;
	return ret;
}

/* edma_chn_init: link, then interrupt, then config, whether or not the
 * engine runs. A retained AP link is refused unless it points into
 * [keep, keep + keep_bytes), this client's own previous ring slot.
 */
static int setup_channels(struct wcn_transport *t, int channels, bool bt,
			  int *claimed, dma_addr_t keep, size_t keep_bytes)
{
	int ret, i;

	for (i = 0; i < channels; i++) {
		struct endpoint *e = &t->ep[i];
		bool rx = inbound(i);
		unsigned int shift = rx ? 24 : 16;
		dma_addr_t base = bus(t, ring(t, i));
		u32 high, low, old, config;
		int j;
		unsigned int ch = bt ? i + 1 : channel[i];

		e->ch = t->regs + CHANNEL(ch);
		e->enable = rx ? IRQ_RX_POP : IRQ_TX_COMPLETE;
		e->cp_mask = rx ? 3 : 12;
		init_completion(&e->done);
		e->vector = 2 * ch + !rx;
		e->irq = pci_irq_vector(t->p, e->vector);
		ret = request_irq(e->irq, cmd_irq, 0, "jingpad-wcn-cmd", e);
		if (ret)
			return ret;
		(*claimed)++;
		/* Preserve CP-owned opposite link; refuse a foreign AP link. */
		high = readl(e->ch + 20);
		low = readl(e->ch + (rx ? 28 : 24));
		old = (high >> shift) & 255;
		if (old || low) {
			dma_addr_t at = (dma_addr_t)(old & 0x7f) << 32 | low;

			if (!(old & 0x80) || at < keep || at - keep >= keep_bytes)
				return -EBUSY;
		}
		high &= ~(255U << shift);
		for (j = 0; j < ring_size(i); j++) {
			struct desc *d = ring(t, i) + j;
			dma_addr_t next =
				bus(t, ring(t, i) + (j + 1) % ring_size(i));

			d->high = cpu_to_le32(tag(next) << shift);
			if (rx)
				d->next_rx = cpu_to_le32(lower_32_bits(next));
			else
				d->next_tx = cpu_to_le32(lower_32_bits(next));
			d->len = cpu_to_le32(rx ? BIT(25) : BIT(28));
		}
		dma_wmb();
		writel(lower_32_bits(base), e->ch + (rx ? 28 : 24));
		writel(high | tag(base) << shift, e->ch + 20);
		writel((readl(e->ch) & e->cp_mask) | (e->enable << 24), e->ch);
		config = readl(e->ch + 12);
		if (config & BIT(0)) {
			if ((config & (GENMASK(5, 4) | BIT(7) | BIT(13))) !=
			    (BIT(13) | (rx ? BIT(7) : 0))) {
				ret = -EPROTO;
				return ret;
			}
		} else {
			config &= ~(GENMASK(5, 4) | BIT(7));
			config |= BIT(13) | BIT(0) | (rx ? BIT(7) : 0);
		}
		writel(config | (rx ? 0xff0000 : 0), e->ch + 12);
		if (readl(e->ch + (rx ? 28 : 24)) != lower_32_bits(base) ||
		    readl(e->ch + 20) != (high | tag(base) << shift)) {
			ret = -EIO;
			return ret;
		}
	}
	return 0;
}

#include "shared.inc"

int wcn_control_run(struct pci_dev *p, void __iomem *regs, void __iomem *atu,
		    unsigned int stage)
{
	struct wcn_transport t = { .p = p, .regs = regs, .trace_ini = stage == 2 };
	bool safe = true;
	size_t bytes = stage == 5 ? PACKET_ARENA_BYTES : ARENA_BYTES;
	int channels = stage == 5 ? ARRAY_SIZE(channel) : 2;
	u16 cmd, status;
	int i, claimed = 0, ret;

	if (!pci_is_pcie(p))
		return -ENODEV;
	ret = dma_set_mask_and_coherent(&p->dev, DMA_BIT_MASK(33));
	if (ret)
		return ret;
	t.a = dma_alloc_coherent(&p->dev, bytes, &t.dma, GFP_KERNEL);
	if (!t.a)
		return -ENOMEM;
	t.packets = (void *)t.a;
	ret = -ERANGE;
	if (!IS_ALIGNED(t.dma, bytes) || t.dma > DMA_BIT_MASK(33) - bytes + 1)
		goto free;
	ret = pci_alloc_irq_vectors(p, 32, 32, PCI_IRQ_MSI);
	if (ret < 0)
		goto free;
	ret = pause_dma(regs, true);
	if (ret)
		goto vectors;
	/* No host-tagged source, destination, or next link from the CP's
	 * startup. Do not grant BME on the strength of fresh sync alone.
	 */
	for (i = 0; i < 16; i++) {
		if (readl(regs + CHANNEL(i) + 20) & 0x80808080) {
			ret = -EBUSY;
			goto vectors;
		}
	}
	ret = setup_channels(&t, channels, stage >= 6, &claimed, 0, 0);
	if (ret)
		goto vectors;
	ret = outbound(atu, 0, t.dma, bytes) ?: outbound(atu, 1, t.dma, bytes);
	if (ret)
		goto vectors;
	dev_info(&p->dev, "fresh MSI %u/%u, DMA aperture %pad +%zuKiB\n",
		 t.ep[0].vector, t.ep[1].vector, &t.dma,
		 bytes / 1024);
	pci_set_master(p);
	if (pci_read_config_word(p, PCI_COMMAND, &cmd) || cmd == 0xffff ||
	    !(cmd & PCI_COMMAND_MASTER))
		ret = -EIO;
	else
		ret = pause_dma(regs, false);
	if (!ret)
		ret = stage == 7 ? wcn_bt_adapter(p, &t) :
			stage == 6 ? wcn_bt_trial(p, &t) : wcn_commands(p, &t, stage);
	safe = !pause_dma(regs, true);
	for (i = 0; i < channels; i++) {
		writel(0, t.ep[i].ch + 12);
		writel(0x1f000000, t.ep[i].ch);
	}
	if (stage >= 5)
		for (i = 0; i < channels; i++) {
			synchronize_irq(t.ep[i].irq);
			writel(0x1f000000, t.ep[i].ch);
			if ((readl(t.ep[i].ch) & 31) ||
			    (readl(t.ep[i].ch + 12) & 1))
				safe = false;
		}
	pci_clear_master(p);
	if (pci_read_config_word(p, PCI_COMMAND, &cmd) || cmd == 0xffff ||
	    (cmd & PCI_COMMAND_MASTER) ||
	    !pci_wait_for_pending_transaction(p) ||
	    pcie_capability_read_word(p, PCI_EXP_DEVSTA, &status) ||
	    (status & PCI_EXP_DEVSTA_TRPND))
		safe = false;
	if (!safe) {
		dev_crit(
			&p->dev,
			"DMA not proven drained: quarantining coherent arena; reset now\n");
		ret = -EIO;
	} else {
		dev_info(
			&p->dev,
			"DMA paused, master off, pending clear; MSI %u=%d %u=%d\n",
			t.ep[0].vector, atomic_read(&t.ep[0].count),
			t.ep[1].vector, atomic_read(&t.ep[1].count));
	}
vectors:
	while (claimed--) {
		struct endpoint *e = &t.ep[claimed];

		free_irq(e->irq, e);
		writel(0, e->ch + 12);
		writel(0, e->ch + (inbound(claimed) ? 28 : 24));
		writel(readl(e->ch + 20) &
			       ~(255U << (inbound(claimed) ? 24 : 16)),
		       e->ch + 20);
	}
	writel(0, atu + 0x10004);
	writel(0, atu + 0x10204);
	readl(atu + 0x10204);
	pci_free_irq_vectors(p);
free:
	if (safe) {
		if (stage >= 5)
			memzero_explicit(t.a, bytes);
		dma_free_coherent(&p->dev, bytes, t.a, t.dma);
	}
	return ret;
}
