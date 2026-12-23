// SPDX-License-Identifier: GPL-2.0-only
/* marlin3_pcie/{msg.h,cmdevt.c,api_version.c}, PCI HIF offset is zero. */
#include <linux/etherdevice.h>
#include <linux/firmware.h>
#include <linux/hex.h>
#include <linux/unaligned.h>
#include "commands.h"
#include "station-rx.h"

static char *board_mac;
module_param(board_mac, charp, 0400);
MODULE_PARM_DESC(board_mac, "station address from board when GET_INFO MAC is invalid");

/* A message that is not the reply to command ID with STAMP and is
 * dropped (station-rx.h wcn_cmd_stale).
 */
static bool stale(const u8 *rx, size_t n, u8 id, u32 stamp)
{
	return wcn_cmd_stale(rx, n, id, stamp, WCN_EVENT_COEX_BT, wcn_daily);
}

int wcn_cmd(struct control *c, u8 id, const void *data, size_t size,
	    const u8 **reply, size_t *reply_size)
{
	u8 *tx;
	const u8 *rx;
	size_t n;
	u16 plen;
	u32 stamp = ++c->stamp;
	int ret;

	if (size > WCN_TX_MAX - 12)
		return -EMSGSIZE;
	tx = kzalloc(size + 12, GFP_KERNEL);
	if (!tx)
		return -ENOMEM;
	tx[0] = BIT(4) | c->ctx << 5;
	tx[1] = id;
	put_unaligned_le16(size + 12, tx + 2);
	put_unaligned_le32(stamp, tx + 4);
	memcpy(tx + 12, data, size);
	ret = wcn_exchange(c->transport, tx, size + 12, &rx, &n);
	kfree(tx);
	/* An event can take the posted RX buffer before the reply, e.g. the
	 * coex BT event to a WLAN client opened while BT runs (inferred from
	 * a run on the tablet), or a message left from this client's previous
	 * open (seen: event 249 before the SYNC reply of the reopen).
	 * The vendor handles events apart from replies and drops a reply
	 * that does not match (cmdevt.c sprdwl_rx_rsp_process): record it
	 * and wait for the reply in a new RX buffer, at most 16 times.
	 */
	for (int skipped = 0; !ret && skipped < (wcn_daily ? 16 : 2) &&
	     stale(rx, n, id, stamp); skipped++) {
		bool event = WCN_HDR_TYPE(rx[0]) == WCN_HDR_EVENT;

		if (event && n >= 13 && rx[1] == WCN_EVENT_COEX_BT)
			dev_info(&c->pdev->dev, "cmd %u: coex event BT %s before the reply\n",
				 id, rx[12] ? "on" : "off");
		else if (skipped < 4)
			dev_info(&c->pdev->dev, "cmd %u stamp %u: %s before the reply dropped, n=%zu header=%*ph\n",
				 id, stamp, event ? "event" : "stale reply",
				 n, (int)min_t(size_t, n, 12), rx);
		ret = wcn_exchange(c->transport, NULL, 0, &rx, &n);
	}
	if (ret) {
		dev_info(&c->pdev->dev, "cmd %u stamp %u: exchange %d\n", id,
			 stamp, ret);
		return ret;
	}
	if (id == 9 && n >= 12)
		dev_info(&c->pdev->dev, "SYNC rx dma_len=%zu header=%*ph stamp_expected=%u\n",
			 n, 12, rx, stamp);
	/* Firmware plen excludes the PCI transfer tail. Never expose that
	 * tail to command parsers or trust a length beyond completed DMA.
	 */
	plen = n >= 12 ? get_unaligned_le16(rx + 2) : 0;
	if (n < 12 || plen < 12 || plen > n ||
	    WCN_HDR_TYPE(rx[0]) != WCN_HDR_CMD || rx[1] != id ||
	    (id != 3 && rx[0] >> 5 != c->ctx) ||
	    get_unaligned_le32(rx + 4) != stamp) {
		dev_info(&c->pdev->dev, "cmd %u stamp %u: unexpected reply n=%zu header=%*ph\n",
			 id, stamp, n, (int)min_t(size_t, n, 12), rx);
		return -EPROTO;
	}
	dev_info(&c->pdev->dev, "cmd %u stamp %u matched, status %d%s\n", id,
		 stamp, (s8)rx[8], rx[0] & WCN_HDR_RESUME ? ", resume bit" : "");
	if (rx[8]) {
		/* The vendor driver logs this rejection and sends section 4 without retry.
		 * The INI caller checks the board length and CRC before send.
		 */
		if (id != 76 || rx[8] != 1 || size != 57 + 6 ||
		    get_unaligned_le32(data) != 3)
			return -EREMOTEIO;
		dev_warn(&c->pdev->dev, "INI section 3 rejected; continuing as on the vendor kernel\n");
	}
	if (id == 3)
		c->ctx = rx[0] >> 5;
	*reply = rx + 12;
	*reply_size = plen - 12;
	return 0;
}

static u16 ini_crc(const u8 *body, size_t size)
{
	u16 crc = 0xffff;
	int i;

	while (size--) {
		crc ^= *body++;
		for (i = 0; i < 8; i++)
			crc = (crc >> 1) ^ ((crc & 1) ? 0xa001 : 0);
	}
	return crc;
}

int wcn_commands(struct pci_dev *p, struct wcn_transport *t, unsigned int stage)
{
	/* Advertise only implemented command/event ABIs. */
	u8 versions[260] = { [0] = 1,	   [4 + 9] = 1,	 [4 + 76] = 1,
			     [4 + 1] = 2,  [4 + 2] = 1,	 [4 + 3] = 1,
			     [4 + 4] = 1,  [4 + 11] = 3, [4 + 130] = 1,
			     [4 + 131] = 1 };
	static const u16 sizes[] = { 328, 1464, 57, 3 };
	static const u16 crcs[] = { 49533, 1770, 8439, 18003 };
	u8 mac[ETH_ALEN];
	static const u8 info[] = { 2, 0, 1, 0, 0 };
	struct control c = { .pdev = p,
			     .transport = t,
			     .stamp = jiffies_to_msecs(jiffies) };
	const u8 *rx;
	size_t n;
	int i, ret;

	static const u8 packet_ids[] = { 10, 13, 14, 25, 72, 128, 129, 245 };
	/* cdba942 reorder.c: BA cmd 68 / event 243, driver version 1 each. */
	static const u8 ba_ids[] = { 68, 243 };

	if (stage == 5) {
		for (i = 0; i < ARRAY_SIZE(packet_ids); i++)
			versions[4 + packet_ids[i]] = 1;
		for (i = 0; i < ARRAY_SIZE(ba_ids); i++)
			versions[4 + ba_ids[i]] = 1;
		/* Daily TX block ack: WIFI_CMD_ADDBA_REQ, driver version 1
		 * (api_version.c ID 40).
		 */
		if (wcn_daily)
			versions[4 + 40] = 1;
#ifdef WCN_SLEEP
		/* Daily-sleep build: WIFI_CMD_POWER_SAVE and
		 * WIFI_EVENT_SUSPEND_RESUME, driver version 1 each
		 * (cdba942 api_version.c IDs 5 and 0xf8).
		 */
		if (wcn_daily) {
			versions[4 + 5] = 1;
			versions[4 + 248] = 1;
		}
#endif
	}
	/* Daily: a reopen after a station that ended without CLOSE finds
	 * what the firmware still had for the old open (the
	 * POWER_SAVE reply, 08 05 ..., in the first buffer of open 2). Drop
	 * what comes within 50 ms of a posted buffer before SYNC; later
	 * leftovers are stale() in the SYNC wait.
	 */
	if (stage == 5 && wcn_daily) {
		ret = wcn_rx_discard(t, 50, 16);
		if (ret < 0)
			return ret;
		dev_info(&p->dev, "before SYNC: %d port 1 messages discarded\n",
			 ret);
	}
	ret = wcn_cmd(&c, 9, versions, sizeof(versions), &rx, &n);
	if (ret)
		return ret;
	if (n != sizeof(versions) || get_unaligned_le32(rx) != 1 ||
	    rx[4 + 9] != 1)
		return -EPROTO;
	memcpy(c.api, rx + 4, sizeof(c.api));
	dev_info(&p->dev, "SYNC APIs 2/11/130/131=%u/%u/%u/%u\n",
		 c.api[2], c.api[11], c.api[130], c.api[131]);
	for (i = 0; i < ARRAY_SIZE(packet_ids); i++)
		dev_info(&p->dev, "SYNC station API %u=%u\n", packet_ids[i],
			 c.api[packet_ids[i]]);
	dev_info(&p->dev, "SYNC BA API 68/243/40=%u/%u/%u\n", c.api[68],
		 c.api[243], c.api[40]);
#ifdef WCN_SLEEP
	dev_info(&p->dev, "SYNC sleep API 5/248=%u/%u\n", c.api[5], c.api[248]);
#endif
	if (stage == 1)
		return 0;
	if (c.api[76] != 1)
		return -EPROTONOSUPPORT;
	for (i = 0; i < ARRAY_SIZE(sizes); i++) {
		const struct firmware *fw;
		char name[40];

		snprintf(name, sizeof(name), "jingpad/sc2355/ini-%d.bin",
			 i + 1);
		ret = request_firmware_direct(&fw, name, &p->dev);
		if (ret)
			return ret;
		ret = -EBADMSG;
		if (fw->size == sizes[i] + 6 &&
		    get_unaligned_le32(fw->data) == i + 1 &&
		    get_unaligned_le16(fw->data + fw->size - 2) == crcs[i] &&
		    ini_crc(fw->data + 4, sizes[i]) == crcs[i])
			ret = wcn_cmd(&c, 76, fw->data, fw->size, &rx, &n);
		release_firmware(fw);
		if (ret)
			return dev_err_probe(&p->dev, ret,
					     "INI section %d stopped\n", i + 1);
	}
	if (stage == 2)
		return 0;
	dev_info(&p->dev, "FW API GET_INFO=%u OPEN=%u CLOSE=%u\n",
		 c.api[1], c.api[3], c.api[4]);
	if (c.api[1] != 2 || c.api[3] != 1 || c.api[4] != 1)
		return -EPROTONOSUPPORT;
	ret = wcn_cmd(&c, 1, info, sizeof(info), &rx, &n);
	if (ret)
		return ret;
	/* fw_info v2: 24-byte prefix, 52-byte wiphy_sec2, station MAC. */
	if (n < 82)
		return dev_err_probe(&p->dev, -EPROTO,
				     "GET_INFO missing station MAC (reply %zu bytes)\n", n);
	if (is_valid_ether_addr(rx + 76)) {
		ether_addr_copy(mac, rx + 76);
	} else if (board_mac && strlen(board_mac) == 17 && mac_pton(board_mac, mac) &&
		   is_valid_ether_addr(mac)) {
		dev_info(&p->dev, "GET_INFO MAC invalid; using board address\n");
	} else {
		return -EADDRNOTAVAIL;
	}
	dev_info(&p->dev, "GET_INFO firmware %08x capabilities %08x\n",
		 get_unaligned_le32(rx + 8), get_unaligned_le32(rx + 16));
	if (stage == 5)
		for (i = 0; i < ARRAY_SIZE(packet_ids); i++)
			if (c.api[packet_ids[i]] != 1)
				return -EPROTONOSUPPORT;
	return wcn_station(&c, mac, stage);
}
