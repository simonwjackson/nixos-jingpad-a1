// SPDX-License-Identifier: GPL-2.0-only
/* Isolated SC2355 adapter. Only the PCI owner may stop the DMA engine. */
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/hex.h>
#include <linux/unaligned.h>
#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci_core.h>
#include <net/bluetooth/hci_h4.h>
#include "transport.h"

static bool bt_finish;
module_param(bt_finish, bool, 0600);

struct adapter {
	struct hci_dev *hdev;
	struct wcn_transport *t;
	/* RX and TX run here, never on a system workqueue (another module's
	 * flush_scheduled_work() must not wait for them). The vendor's tty.c
	 * has its own SPRDBT_RX_QUEUE; max_active 2 keeps RX and TX
	 * concurrent, as they were on system_wq.
	 */
	struct workqueue_struct *wq;
	struct work_struct rx;
	struct work_struct tx;
	struct sk_buff_head queue;
	struct sk_buff *partial;
	bdaddr_t addr;
	u8 pskey[160], rf[252];
	bool opened, posted;
	atomic_t error;
};

/*
 * Clear supported-command bits before HCI core reads them. This firmware answered
 * Write Default Link Policy (byte 5 bit 4) with 0x12.
 * The C1-011 libbluetooth.so sends the same feature-masked policy without
 * a status check, so a rejected write leaves the controller default, as
 * skipping it does. Set Event Mask Page 2 (22/2) and LE Set Default PHY
 * (35/5) also take feature-derived parameters; that stack never sends them.
 */
static const struct { u8 byte, bit; } masked[] = { { 5, 0x10 }, { 22, 0x04 }, { 35, 0x20 } };

static int receive_event(struct hci_dev *hdev, struct sk_buff *skb)
{
	u8 *e = skb->data;
	unsigned int i;

	/* event, plen, credits, opcode, status: return parameters follow */
	if (skb->len < 6 || e[0] != HCI_EV_CMD_COMPLETE || e[5])
		return hci_recv_frame(hdev, skb);
	switch (get_unaligned_le16(e + 3)) {
	case HCI_OP_READ_LOCAL_FEATURES:
		if (skb->len >= 6 + 8)
			bt_dev_info(hdev, "JINGPAD-BT7: LMP features %8phN", e + 6);
		break;
	case HCI_OP_LE_READ_LOCAL_FEATURES:
		if (skb->len >= 6 + 8)
			bt_dev_info(hdev, "JINGPAD-BT7: LE features %8phN", e + 6);
		break;
	case HCI_OP_READ_LOCAL_COMMANDS:
		if (skb->len < 6 + 64)
			break;
		bt_dev_info(hdev, "JINGPAD-BT7: commands %64phN", e + 6);
		for (i = 0; i < ARRAY_SIZE(masked); i++)
			e[6 + masked[i].byte] &= ~masked[i].bit;
		break;
	}
	return hci_recv_frame(hdev, skb);
}

static const struct h4_recv_pkt types[] = {
	{ H4_RECV_ACL, .recv = hci_recv_frame },
	{ H4_RECV_SCO, .recv = hci_recv_frame },
	{ H4_RECV_EVENT, .recv = receive_event },
};

static void receive(struct work_struct *work)
{
	struct adapter *a = container_of(work, struct adapter, rx);
	int n = wcn_reap(a->t, 1, false);

	if (n != -EAGAIN) {
		if (n <= 0 || n > 2048) {
			atomic_set(&a->error, n < 0 ? n : -EPROTO);
			return;
		}
		a->partial = h4_recv_skb(a->hdev, NULL, NULL, a->partial,
					wcn_buf(a->t, 1), n, types, ARRAY_SIZE(types));
		if (IS_ERR(a->partial)) {
			atomic_set(&a->error, PTR_ERR(a->partial));
			a->partial = NULL;
			return;
		}
		wcn_post(a->t, 1, 0);
	}

}

static void transmit(struct work_struct *work)
{
	struct adapter *a = container_of(work, struct adapter, tx);
	struct sk_buff *skb;
	u8 *buf = wcn_buf(a->t, 0);

	while (READ_ONCE(a->opened) && !atomic_read(&a->error) &&
	       (skb = skb_dequeue(&a->queue))) {
		size_t len = skb->len + 1;
		unsigned int pad = hci_skb_pkt_type(skb) == HCI_SCODATA_PKT ? 0 : 4 - len % 4;
		int rc;

		buf[0] = hci_skb_pkt_type(skb);
		rc = skb_copy_bits(skb, 0, buf + 1, skb->len);
		kfree_skb(skb);
		if (!rc) {
			memset(buf + len, 0, pad);
			wcn_post(a->t, 0, len + pad);
			rc = wcn_reap(a->t, 0, true);
		}
		if (rc < 0)
			atomic_set(&a->error, rc);
	}
}

static int adapter_send(struct hci_dev *hdev, struct sk_buff *skb)
{
	struct adapter *a = hci_get_drvdata(hdev);
	int rc = 0;

	switch (hci_skb_pkt_type(skb)) {
	case HCI_COMMAND_PKT:
	case HCI_ACLDATA_PKT:
	case HCI_SCODATA_PKT:
		break;
	default:
		return -EOPNOTSUPP;
	}
	if (skb->len > WCN_TX_MAX - 5)
		return -EMSGSIZE;
	spin_lock_bh(&a->queue.lock);
	if (!a->opened || atomic_read(&a->error))
		rc = -EIO;
	else if (a->queue.qlen >= 16)
		rc = -ENOBUFS;
	else {
		__skb_queue_tail(&a->queue, skb);
		queue_work(a->wq, &a->tx);
	}
	spin_unlock_bh(&a->queue.lock);
	return rc;
}

static int adapter_flush(struct hci_dev *hdev)
{
	struct adapter *a = hci_get_drvdata(hdev);

	skb_queue_purge(&a->queue);
	flush_work(&a->tx); /* posted TX is not reusable before TX_COMPLETE */
	return atomic_read(&a->error);
}

static int adapter_close(struct hci_dev *hdev)
{
	struct adapter *a = hci_get_drvdata(hdev);
	int ret;

	spin_lock_bh(&a->queue.lock);
	WRITE_ONCE(a->opened, false);
	spin_unlock_bh(&a->queue.lock);
	adapter_flush(hdev);
	wcn_bt_rx_notify(a->t, NULL, NULL);
	cancel_work_sync(&a->rx);
	ret = wcn_bt_pause(a->t, true);
	if (ret)
		atomic_set(&a->error, ret);
	kfree_skb(a->partial);
	a->partial = NULL;
	return atomic_read(&a->error);
}

static int adapter_open(struct hci_dev *hdev)
{
	struct adapter *a = hci_get_drvdata(hdev);
	int n;

	if (atomic_read(&a->error))
		return -EIO;
	/* Discard a pre-close completion while the engine is paused. */
	if (a->posted) {
		n = wcn_reap(a->t, 1, false);
		if (n != -EAGAIN) {
			if (n <= 0 || n > 2048) {
				atomic_set(&a->error, -EPROTO);
				return -EPROTO;
			}
			a->posted = false;
		}
	}
	n = wcn_bt_pause(a->t, false);
	if (n) {
		atomic_set(&a->error, n);
		return n;
	}
	if (!a->posted) {
		wcn_post(a->t, 1, 0);
		a->posted = true;
	}
	WRITE_ONCE(a->opened, true);
	wcn_bt_rx_notify(a->t, a->wq, &a->rx);
	queue_work(a->wq, &a->rx); /* also cover a completion before IRQ attachment */
	return 0;
}

static int settings_cmd(struct hci_dev *hdev, u16 op, const void *data, u8 len)
{
	struct sk_buff *skb = __hci_cmd_sync(hdev, op, len, data, 2 * HZ);
	int rc;

	if (IS_ERR(skb))
		return PTR_ERR(skb);
	rc = !skb->len || skb->data[0] ? -EPROTO : 0;
	if (op == 0xfca1 && (skb->len != 3 || skb->data[1] ||
			     skb->data[2] != ((const u8 *)data)[2]))
		rc = -EPROTO;
	kfree_skb(skb);
	return rc;
}

static int adapter_addr(struct hci_dev *hdev, const bdaddr_t *addr)
{
	struct adapter *a = hci_get_drvdata(hdev);

	if (bacmp(addr, &a->addr))
		return -EINVAL;
	memcpy(a->pskey + 20, addr, sizeof(*addr));
	return settings_cmd(hdev, 0xfca0, a->pskey, sizeof(a->pskey));
}

static int adapter_setup(struct hci_dev *hdev)
{
	struct adapter *a = hci_get_drvdata(hdev);
	const u8 enable[] = { 0, 0, 1 };
	int ret = adapter_addr(hdev, &a->addr) ?:
		settings_cmd(hdev, 0xfca2, a->rf, sizeof(a->rf)) ?:
		settings_cmd(hdev, 0xfca1, enable, sizeof(enable));

	if (ret)
		atomic_set(&a->error, ret);
	return ret;
}

static int adapter_shutdown(struct hci_dev *hdev)
{
	struct adapter *a = hci_get_drvdata(hdev);
	const u8 disable[] = { 0, 0, 0 };
	int rc = settings_cmd(hdev, 0xfca1, disable, sizeof(disable));

	if (rc)
		atomic_set(&a->error, rc);
	return rc;
}

static int load(struct device *dev, const char *name, void *dst, size_t len)
{
	const struct firmware *fw;
	int ret = request_firmware(&fw, name, dev);

	if (ret)
		return ret;
	if (fw->size == len)
		memcpy(dst, fw->data, len);
	else
		ret = -EINVAL;
	release_firmware(fw);
	return ret;
}

int wcn_bt_adapter(struct pci_dev *p, struct wcn_transport *t)
{
	struct adapter a = { .t = t };
	struct hci_dev *hdev;
	bdaddr_t display;
	char text[18] = {};
	int rc;

	rc = load(&p->dev, "jingpad/pskey.bin", a.pskey, sizeof(a.pskey)) ?:
	     load(&p->dev, "jingpad/rf.bin", a.rf, sizeof(a.rf)) ?:
	     load(&p->dev, "jingpad/btmac.txt", text, 17);
	if (rc)
		return rc;
	if (!mac_pton(text, display.b) || !bacmp(&display, BDADDR_ANY) ||
	    !bacmp(&display, BDADDR_NONE))
		return -EINVAL;
	baswap(&a.addr, &display);
	a.wq = alloc_workqueue("jingpad_wcn_bt", WQ_UNBOUND, 2);
	if (!a.wq)
		return -ENOMEM;
	hdev = hci_alloc_dev();
	if (!hdev) {
		destroy_workqueue(a.wq);
		return -ENOMEM;
	}
	a.hdev = hdev;
	INIT_WORK(&a.rx, receive);
	INIT_WORK(&a.tx, transmit);
	skb_queue_head_init(&a.queue);
	SET_HCIDEV_DEV(hdev, &p->dev);
	hdev->bus = HCI_PCI;
	hdev->open = adapter_open;
	hdev->close = adapter_close;
	hdev->flush = adapter_flush;
	hdev->send = adapter_send;
	hdev->setup = adapter_setup;
	hdev->set_bdaddr = adapter_addr;
	hdev->shutdown = adapter_shutdown;
	hci_set_quirk(hdev, HCI_QUIRK_NON_PERSISTENT_SETUP);
	hci_set_drvdata(hdev, &a);
	rc = hci_register_dev(hdev);
	if (rc >= 0) {
		/* The caller is the client's worker on the driver's own
		 * workqueue (shared.inc client_run, pci.c trial_work).
		 */
		while (!READ_ONCE(bt_finish) && !wcn_bt_stopping(p, t) && !atomic_read(&a.error))
			msleep(20);
		hci_unregister_dev(hdev);
		rc = atomic_read(&a.error);
	}
	hci_free_dev(hdev);
	destroy_workqueue(a.wq);
	return rc;
}
