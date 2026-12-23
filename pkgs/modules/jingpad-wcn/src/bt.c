// SPDX-License-Identifier: GPL-2.0-only
/* Single-owner, two-command SC2355 bring-up. No scan or vendor commands. */
#include <linux/unaligned.h>
#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci_core.h>
#include "transport.h"

struct bt_trial {
	struct wcn_transport *transport;
	struct completion done;
	atomic_t expected;
	int result;
};

static int bt_open_close(struct hci_dev *hdev)
{
	return 0;
}

static int bt_send(struct hci_dev *hdev, struct sk_buff *skb)
{
	struct bt_trial *trial = hci_get_drvdata(hdev);
	const u8 *rx;
	size_t n, len;
	struct sk_buff *event;
	u8 tx[8] = { HCI_COMMAND_PKT };
	u16 op;
	int ret;

	if (hci_skb_pkt_type(skb) != HCI_COMMAND_PKT || skb->len != 3 ||
	    skb_copy_bits(skb, 0, tx + 1, 3) || tx[3])
		return -EOPNOTSUPP;
	op = get_unaligned_le16(tx + 1);
	if ((op != HCI_OP_RESET && op != HCI_OP_READ_LOCAL_VERSION) ||
	    atomic_cmpxchg(&trial->expected, op, 0) != op)
		return -EOPNOTSUPP;
	/* sitm appends four zero bytes even to an aligned command. */
	ret = wcn_exchange(trial->transport, tx, sizeof(tx), &rx, &n);
	if (ret)
		return ret;
	len = op == HCI_OP_RESET ? 7 : 15;
	if (n < len || n > ALIGN(len, 4) || rx[0] != HCI_EVENT_PKT ||
	    rx[1] != HCI_EV_CMD_COMPLETE || rx[2] != len - 3 || !rx[3] ||
	    get_unaligned_le16(rx + 4) != op || rx[6] ||
	    memchr_inv(rx + len, 0, n - len))
		return -EPROTO;
	event = bt_skb_alloc(len - 1, GFP_KERNEL);
	if (!event)
		return -ENOMEM;
	hci_skb_pkt_type(event) = HCI_EVENT_PKT;
	skb_put_data(event, rx + 1, len - 1);
	ret = hci_recv_frame(hdev, event);
	if (ret)
		return ret;
	kfree_skb(skb);
	return 0;
}

static int bt_setup(struct hci_dev *hdev)
{
	struct bt_trial *trial = hci_get_drvdata(hdev);
	struct sk_buff *rsp;
	int ret;

	atomic_set(&trial->expected, HCI_OP_RESET);
	ret = __hci_cmd_sync_status(hdev, HCI_OP_RESET, 0, NULL, 2 * HZ);
	if (!ret) {
		atomic_set(&trial->expected, HCI_OP_READ_LOCAL_VERSION);
		rsp = __hci_cmd_sync(hdev, HCI_OP_READ_LOCAL_VERSION, 0, NULL,
				     2 * HZ);
		if (IS_ERR(rsp)) {
			ret = PTR_ERR(rsp);
		} else {
			if (rsp->len != sizeof(struct hci_rp_read_local_version))
				ret = -EPROTO;
			else
				bt_dev_info(hdev, "reset/version OK: HCI %u rev %04x manufacturer %04x",
					    rsp->data[1], get_unaligned_le16(rsp->data + 2),
					    get_unaligned_le16(rsp->data + 5));
			kfree_skb(rsp);
		}
	}
	atomic_set(&trial->expected, 0);
	trial->result = ret;
	complete(&trial->done);
	return ret;
}

int wcn_bt_trial(struct pci_dev *p, struct wcn_transport *t)
{
	struct bt_trial trial = { .transport = t };
	struct hci_dev *hdev = hci_alloc_dev();
	int ret;

	if (!hdev)
		return -ENOMEM;
	init_completion(&trial.done);
	SET_HCIDEV_DEV(hdev, &p->dev);
	hdev->bus = HCI_PCI;
	hdev->open = bt_open_close;
	hdev->close = bt_open_close;
	hdev->send = bt_send;
	hdev->setup = bt_setup;
	/* Suppress generic controller initialization and management traffic. */
	hci_set_quirk(hdev, HCI_QUIRK_RAW_DEVICE);
	hci_set_drvdata(hdev, &trial);
	ret = hci_register_dev(hdev);
	if (ret >= 0) {
		ret = wait_for_completion_timeout(&trial.done, 6 * HZ) ?
			trial.result : -ETIMEDOUT;
		hci_unregister_dev(hdev);
	}
	hci_free_dev(hdev);
	return ret;
}
