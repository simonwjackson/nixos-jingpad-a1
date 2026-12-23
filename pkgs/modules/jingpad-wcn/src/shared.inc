/* SPDX-License-Identifier: GPL-2.0-only */
/* Included next to setup_channels(): identical descriptor ABI for both HIFs. */
#include "owners.h"
static_assert(sizeof(struct packet_arena) <= WCN_WLAN_SLOT);
static_assert(sizeof(struct arena) <= WCN_BT_SLOT);

struct shared_client {
	struct work_struct work;
	struct wcn_transport t;
	bool bt, stopping;
	/* claimed: IRQs held now; linked: channels whose AP link may be set. */
	int claimed, linked, result;
};
struct shared_core {
	struct mutex lock;
	/* Each client's worker runs from its open to its close (BT: the
	 * adapter, WLAN: the station), so on the driver's own workqueue,
	 * never on a system workqueue that another module's
	 * flush_scheduled_work() waits for (pvrsrvkm's rmmod hung on that).
	 */
	struct workqueue_struct *wq;
	struct wcn_owners owners;
	struct shared_client client[2];
	void __iomem *atu;
	void *arena;
	dma_addr_t dma;
	bool quarantine;
};

bool wcn_shared_stopping(struct pci_dev *p, bool bt)
{
	struct shared_core *c = pci_get_drvdata(p);

	return READ_ONCE(c->client[bt].stopping);
}

bool wcn_bt_stopping(struct pci_dev *p, struct wcn_transport *t)
{
	return t->shared ? wcn_shared_stopping(p, true) : wcn_trial_stopping(p);
}

static void client_run(struct work_struct *work)
{
	struct shared_client *s = container_of(work, struct shared_client, work);

	s->result = s->bt ? wcn_bt_adapter(s->t.p, &s->t) :
			    wcn_commands(s->t.p, &s->t, 5);
	dev_info(&s->t.p->dev, "%s worker ended: %d\n",
		 s->bt ? "BT" : "WLAN", s->result);
}

static int global_gate(struct pci_dev *p, void __iomem *regs, bool stop)
{
	u16 cmd, status;
	int ret = 0;

	if (stop) {
		ret = pause_dma(regs, true);
		pci_clear_master(p);
	} else {
		pci_set_master(p);
	}
	if (pci_read_config_word(p, PCI_COMMAND, &cmd) || cmd == 0xffff ||
	    !!(cmd & PCI_COMMAND_MASTER) == stop)
		return -EIO;
	if (!stop)
		return pause_dma(regs, false);
	if (!pci_wait_for_pending_transaction(p) ||
	    pcie_capability_read_word(p, PCI_EXP_DEVSTA, &status) ||
	    (status & PCI_EXP_DEVSTA_TRPND))
		return -EIO;
	return ret;
}

/* Module removal only (vendor sprd_pcie_remove: edma_hw_pause), after both
 * workers have exited. Even after this drain do not reuse packet backing
 * pages: firmware may remember posted MH RX addresses.
 */
static int retire_links(struct shared_core *c)
{
	struct wcn_transport *t = &c->client[0].t;
	int ret = global_gate(t->p, t->regs, true);
	int j;

	for (j = 0; j < 2; j++) {
		struct shared_client *s = &c->client[j];

		while (s->linked) {
			int i = --s->linked;
			void __iomem *ch = t->regs + CHANNEL(j ? i + 1 : channel[i]);
			int off = inbound(i) ? 28 : 24;
			u32 mask = 255U << (inbound(i) ? 24 : 16);

			writel(0, ch + 12);
			writel(0x1f000000, ch);
			if (i < s->claimed) {
				free_irq(s->t.ep[i].irq, &s->t.ep[i]);
				s->claimed = i;
			}
			writel(0x1f000000, ch);
			writel(0, ch + off);
			writel(readl(ch + 20) & ~mask, ch + 20);
			if ((readl(ch + 12) & 1) || (readl(ch) & 31) ||
			    readl(ch + off) || (readl(ch + 20) & mask))
				ret = -EIO;
		}
	}
	if (ret)
		c->quarantine = true;
	else
		dev_info(&t->p->dev, "remove: DMA paused, master off, pending clear\n");
	owner_drained(&c->owners, !ret);
	return ret;
}

/* Vendor mchn_deinit/edma_chn_deinit: no engine pause at a client close.
 * Stop this client's channels and causes; its parked links stay until the
 * next open relinks them or removal clears them.
 */
static int client_close(struct shared_core *c, bool bt)
{
	struct shared_client *s = &c->client[bt];
	int i, ret = owner_put(&c->owners, BIT(bt));

	if (ret)
		return ret;
	WRITE_ONCE(s->stopping, true);
	flush_work(&s->work);
	ret = gate(&s->t, s->claimed, true);
	for (i = 0; i < s->claimed; i++) {
		struct endpoint *e = &s->t.ep[i];

		/* Mask this client's AP cause, never the peer's vector. */
		writel((readl(e->ch) & e->cp_mask) | e->enable << 24, e->ch);
		synchronize_irq(e->irq);
		if ((readl(e->ch) & e->enable) || (readl(e->ch + 12) & 1))
			ret = -EIO;
	}
	/* On an uncertain stop keep the handlers until removal. */
	if (!ret)
		while (s->claimed) {
			struct endpoint *e = &s->t.ep[--s->claimed];

			free_irq(e->irq, e);
		}
	dev_info(&s->t.p->dev, "%s closed: channels stopped rc=%d, engine running, peer mask=%x\n",
		 bt ? "BT" : "WLAN", ret, c->owners.active);
	/* Daily: the WLAN station ends with its association, and its result
	 * (-ENOLINK unless a local disconnect after traffic) is no fault of
	 * the channels; only a channel stop failure blocks the reopen.
	 */
	if (wcn_daily && !bt && !ret && s->result)
		dev_info(&s->t.p->dev, "WLAN station result %d; reopen allowed\n", s->result);
	else
		ret = ret ?: s->result;
	if (ret)
		c->owners.failed = true;
	return ret;
}

/* Vendor mchn_init/edma_chn_init: install or relink only this client's
 * rings, in a fresh arena slot, whether or not the engine runs. The first
 * open of the load installs while paused and then starts the engine.
 */
static int client_open(struct shared_core *c, bool bt)
{
	struct shared_client *s = &c->client[bt];
	struct wcn_transport *t = &s->t;
	unsigned int n;
	size_t off, slot;
	int ret, first;

	first = owner_get(&c->owners, BIT(bt));
	if (first < 0)
		return first;
	n = c->owners.opens[bt];
	off = owner_slot(BIT(bt), n);
	slot = owner_slot_bytes(BIT(bt));
	t->a = c->arena + off;
	t->packets = (void *)t->a;
	t->dma = c->dma + off;
	memset(t->slot, 0, sizeof(t->slot));
	memset(t->ep, 0, sizeof(t->ep));
	t->rx_armed = false;
	s->result = 0;
	s->linked = bt ? 2 : ARRAY_SIZE(channel);
	WRITE_ONCE(s->stopping, false);
	/* A reopen may find only its own previous slot's links. */
	ret = setup_channels(t, s->linked, bt, &s->claimed,
			     n > 1 ? t->dma - slot : 0, n > 1 ? slot : 0);
	if (!ret)
		ret = gate(t, s->claimed, false);
	if (!ret && first)
		ret = global_gate(t->p, t->regs, false);
	if (ret) {
		c->owners.failed = true;
		client_close(c, bt);
		return ret;
	}
	dev_info(&t->p->dev, "%s client open: open %u, %s, peer mask=%x\n",
		 bt ? "BT" : "WLAN", n,
		 first ? "engine started" : "relinked in running engine",
		 c->owners.active & ~(1U << bt));
	queue_work(c->wq, &s->work);
	return 0;
}

static ssize_t client_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t n);
static DEVICE_ATTR(wlan_client, 0200, NULL, client_store);
static DEVICE_ATTR(bt_client, 0200, NULL, client_store);

static ssize_t clients_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	struct shared_core *c = dev_get_drvdata(dev);
	ssize_t n;

	mutex_lock(&c->lock);
	n = sysfs_emit(buf, "active=%x wlan_opens=%u bt_opens=%u started=%d failed=%d quarantine=%d\n",
		       c->owners.active, c->owners.opens[0], c->owners.opens[1],
		       c->owners.started, c->owners.failed, c->quarantine);
	mutex_unlock(&c->lock);
	return n;
}
static DEVICE_ATTR(clients, 0400, clients_show, NULL);
static struct attribute *shared_attrs[] = {
	&dev_attr_wlan_client.attr, &dev_attr_bt_client.attr,
	&dev_attr_clients.attr, NULL,
};
static const struct attribute_group shared_group = { .attrs = shared_attrs };

static ssize_t client_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t n)
{
	struct shared_core *c = dev_get_drvdata(dev);
	bool bt = attr == &dev_attr_bt_client, on;
	int ret = kstrtobool(buf, &on);

	if (ret)
		return ret;
	mutex_lock(&c->lock);
	ret = on ? client_open(c, bt) : client_close(c, bt);
	mutex_unlock(&c->lock);
	return ret ? ret : n;
}

int wcn_shared_probe(struct pci_dev *p, void __iomem *regs, void __iomem *atu)
{
	struct shared_core *c;
	int ret, i;

	if (!pci_is_pcie(p))
		return -ENODEV;
	c = devm_kzalloc(&p->dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	mutex_init(&c->lock);
	c->wq = devm_alloc_workqueue(&p->dev, "jingpad_wcn_clients", WQ_UNBOUND, 2);
	if (!c->wq)
		return -ENOMEM;
	c->atu = atu;
	for (i = 0; i < 2; i++) {
		struct shared_client *s = &c->client[i];

		s->bt = i;
		s->t.p = p;
		s->t.regs = regs;
		s->t.shared = true;
		INIT_WORK(&s->work, client_run);
	}
	ret = dma_set_mask_and_coherent(&p->dev, DMA_BIT_MASK(33));
	if (ret)
		return ret;
	c->arena = dma_alloc_coherent(&p->dev, WCN_SHARED_ARENA, &c->dma,
				      GFP_KERNEL);
	if (!c->arena)
		return -ENOMEM;
	ret = -ERANGE;
	if (!IS_ALIGNED(c->dma, WCN_SHARED_ARENA) ||
	    c->dma > DMA_BIT_MASK(33) - WCN_SHARED_ARENA + 1) {
		/* With DMA_CMA the alignment is 2^min(order, CMA_ALIGNMENT)
		 * pages (kernel/dma/contiguous.c).
		 */
		dev_err(&p->dev, "shared arena at %pad: not %lu aligned or above 33 bits\n",
			&c->dma, WCN_SHARED_ARENA);
		goto free;
	}
	ret = pci_alloc_irq_vectors(p, 32, 32, PCI_IRQ_MSI);
	if (ret < 0)
		goto free;
	ret = pause_dma(regs, true);
	if (ret)
		goto vectors;
	for (i = 0; i < 16; i++)
		if (readl(regs + CHANNEL(i) + 20) & 0x80808080) {
			ret = -EBUSY;
			goto vectors;
		}
	ret = outbound(atu, 0, c->dma, WCN_SHARED_ARENA) ?:
	      outbound(atu, 1, c->dma, WCN_SHARED_ARENA);
	if (!ret) {
		pci_set_drvdata(p, c);
		ret = sysfs_create_group(&p->dev.kobj, &shared_group);
		if (!ret)
			return 0;
		pci_set_drvdata(p, NULL);
	}
	writel(0, atu + 0x10004);
	writel(0, atu + 0x10204);
	readl(atu + 0x10204);
vectors:
	pci_free_irq_vectors(p);
free:
	dma_free_coherent(&p->dev, WCN_SHARED_ARENA, c->arena, c->dma);
	return ret;
}

void wcn_shared_remove(struct pci_dev *p)
{
	struct shared_core *c = pci_get_drvdata(p);
	int ret, i;

	if (!c)
		return;
	sysfs_remove_group(&p->dev.kobj, &shared_group);
	for (i = 0; i < 2; i++)
		if (c->owners.active & BIT(i))
			client_close(c, i);
	ret = retire_links(c);
	writel(0, c->atu + 0x10004);
	writel(0, c->atu + 0x10204);
	if (readl(c->atu + 0x10004) || readl(c->atu + 0x10204))
		ret = -EIO;
	pci_free_irq_vectors(p);
	if (!ret && !c->quarantine) {
		memzero_explicit(c->arena, WCN_SHARED_ARENA);
		dma_free_coherent(&p->dev, WCN_SHARED_ARENA, c->arena, c->dma);
	} else {
		dev_crit(&p->dev, "shared DMA drain uncertain: quarantining arena\n");
	}
	pci_set_drvdata(p, NULL);
}
#ifdef WCN_SLEEP
/* Sleep build (WCN_SLEEP): system sleep of the
 * shared owner, after the vendor's sprdwcn pcie.c sprd_ep_suspend and
 * sprd_ep_resume. Suspend: the WLAN station's half (power_notify, see
 * fullmac.c), the eDMA pause (edma_hw_pause: the same PAUSE bit as the
 * module removal), the PCI state saved, then D3hot when D3HOT (the vendor
 * also enables PME; this does not: no wake source is wanted here).
 * Resume: D0 and the saved state (the PCI core has usually done both in
 * its resume_noirq already), the ATU windows checked and set again if
 * lost (the vendor's sprd_ep_addr_map sets them on every resume), the
 * eDMA running again (edma_hw_restore), then the station's half. The BT
 * client has no power_notify in the vendor driver either; the Bluetooth
 * core suspends hci0 before the freeze. The vendor's write of 0 to config
 * offset 0x60 at resume is not done (its meaning is not known); the value
 * is logged.
 */
static DEFINE_MUTEX(sleep_lock);
static void *sleep_station;
static bool sleep_paused, sleep_d3hot;

void wcn_sleep_station(void *station)
{
	mutex_lock(&sleep_lock);
	sleep_station = station;
	mutex_unlock(&sleep_lock);
}

/* pci.c inbound(): BAR BAR at TARGET, then enabled. */
static bool sleep_inbound_ok(void __iomem *atu, unsigned int bar, u32 target)
{
	void __iomem *r = atu + 0x10100 + bar * 0x100;

	return readl(r + 4) == (0xc0000000 | (bar << 8)) &&
	       readl(r + 0x14) == target && readl(r + 0x10) == 0xffffff;
}

static int sleep_inbound_set(void __iomem *atu, unsigned int bar, u32 target)
{
	void __iomem *r = atu + 0x10100 + bar * 0x100;
	const u32 v[] = { 0, target, 0, 0, 0xffffff };
	const unsigned int off[] = { 4, 0x14, 0x18, 0, 0x10 };
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(v); i++) {
		writel(v[i], r + off[i]);
		if (readl(r + off[i]) != v[i])
			return -EIO;
	}
	writel(0xc0000000 | (bar << 8), r + 4);
	return readl(r + 4) == (0xc0000000 | (bar << 8)) ? 0 : -EIO;
}

static bool sleep_outbound_ok(void __iomem *atu, int bank, dma_addr_t base,
			      size_t bytes)
{
	void __iomem *r = atu + 0x10000 + bank * 0x200;
	u32 low = lower_32_bits(base);

	if (bank != upper_32_bits(base))
		return !readl(r + 4);
	return readl(r + 4) == BIT(31) && readl(r + 8) == low &&
	       readl(r + 12) == 0x80 + bank && readl(r + 16) == low + bytes - 1 &&
	       readl(r + 20) == low && readl(r + 24) == bank;
}

int wcn_shared_suspend(struct pci_dev *p, bool d3hot)
{
	struct shared_core *c = pci_get_drvdata(p);
	int ret = 0;

	if (!c)
		return 0;
	mutex_lock(&sleep_lock);
	if (sleep_station) {
		ret = wcn_station_sleep(sleep_station, true);
		if (ret)
			goto out;
	}
	if (c->owners.started) {
		ret = pause_dma(c->client[0].t.regs, true);
		if (ret) {
			dev_err(&p->dev, "sleep: eDMA pause failed: %d\n", ret);
			if (sleep_station)
				wcn_station_sleep(sleep_station, false);
			goto out;
		}
		sleep_paused = true;
	}
	pci_save_state(p);
	sleep_d3hot = d3hot;
	if (d3hot) {
		ret = pci_set_power_state(p, PCI_D3hot);
		if (ret)
			dev_info(&p->dev, "sleep: D3hot: %d; staying in D0\n", ret);
		sleep_d3hot = !ret;
		ret = 0;
	}
	dev_info(&p->dev, "sleep: owner suspended: eDMA %s, %s, clients %x\n",
		 sleep_paused ? "paused" : "never started",
		 sleep_d3hot ? "D3hot" : "D0", c->owners.active);
out:
	mutex_unlock(&sleep_lock);
	return ret;
}

int wcn_shared_resume(struct pci_dev *p)
{
	struct shared_core *c = pci_get_drvdata(p);
	void __iomem *atu;
	u32 id = 0, v60 = 0;
	u16 cmd = 0;
	int ret = 0, lost = 0;

	if (!c)
		return 0;
	atu = c->atu;
	mutex_lock(&sleep_lock);
	if (sleep_d3hot) {
		ret = pci_set_power_state(p, PCI_D0);
		if (ret)
			dev_err(&p->dev, "sleep: D0: %d\n", ret);
	}
	pci_restore_state(p);
	pci_read_config_dword(p, PCI_VENDOR_ID, &id);
	pci_read_config_word(p, PCI_COMMAND, &cmd);
	pci_read_config_dword(p, 0x60, &v60);
	if (!sleep_inbound_ok(atu, 0, 0x40000000)) {
		lost |= BIT(0);
		ret = ret ?: sleep_inbound_set(atu, 0, 0x40000000);
	}
	if (!sleep_inbound_ok(atu, 2, 0x40400000)) {
		lost |= BIT(1);
		ret = ret ?: sleep_inbound_set(atu, 2, 0x40400000);
	}
	if (!sleep_outbound_ok(atu, 0, c->dma, WCN_SHARED_ARENA) ||
	    !sleep_outbound_ok(atu, 1, c->dma, WCN_SHARED_ARENA)) {
		lost |= BIT(2);
		ret = ret ?: outbound(atu, 0, c->dma, WCN_SHARED_ARENA) ?:
			     outbound(atu, 1, c->dma, WCN_SHARED_ARENA);
	}
	dev_info(&p->dev, "sleep: resume: id %08x command %04x config 0x60 %08x, ATU %s (lost mask %x): %d\n",
		 id, cmd, v60, lost ? "set again" : "kept", lost, ret);
	if (!ret && id != 0x23551db3)
		ret = -ENODEV;
	if (!ret && sleep_paused) {
		ret = pause_dma(c->client[0].t.regs, false);
		if (!ret)
			sleep_paused = false;
		else
			dev_err(&p->dev, "sleep: eDMA did not run again: %d\n", ret);
	}
	if (sleep_station) {
		if (ret)
			dev_err(&p->dev, "sleep: station not resumed (owner %d)\n", ret);
		else
			ret = wcn_station_sleep(sleep_station, false);
	}
	sleep_d3hot = false;
	mutex_unlock(&sleep_lock);
	return ret;
}
#endif
