// SPDX-License-Identifier: GPL-2.0-only
/* SC2355 PCI station trial. The sleeping poller and cfg80211 callbacks
 * share one mutex. IRQs never touch packet ownership or cfg80211 state.
 */
#include <linux/inetdevice.h>
#include "station.h"
#define CTX(s) ((s)->control->ctx)
#define HIF(s) ((s)->control->transport)
#define WCN_HW_CCMP 2
/* cdba942 cmdevt.h WIFI_CMD_POWER_SAVE, sub_type SPRDWL_SUSPEND_RESUME. */
#define WCN_CMD_POWER_SAVE 5
#define WCN_PS_SUSPEND_RESUME 5
/* cdba942 cmdevt.h WIFI_EVENT_SUSPEND_RESUME (api_version.c ID 0xf8). */
#define WCN_EVENT_SUSPEND_RESUME 0xf8
#ifdef WCN_SLEEP
#define WCN_SOFT_STATUS(id) ((id) == WCN_CMD_POWER_SAVE)
#else
#define WCN_SOFT_STATUS(id) false
#endif
#include "addr-list.h"
#include "station-rx.h"
#define RX_CAP 1676

static void put5(u8 *p, u64 addr)
{
	put_unaligned_le32(addr, p);
	p[4] = addr >> 32;
}
/* WHERE names the caller; s->why, when set, the check that refused the
 * message (proto()). No payload bytes.
 */
int fullmac_fail(struct station *s, int err, const char *where)
{
	if (!s->error)
		dev_err(&s->control->pdev->dev,
			"station trial stopped: %d at %s%s%s, command %u, stopping %d\n",
			err, where, s->why ? ": " : "", s->why ?: "",
			s->cmd_id, s->stopping);
	s->error = err;
	netif_carrier_off(s->wdev.netdev);
	complete(&s->start);
	return err;
}
/* A refused message: remember the first check that refused it. */
int fullmac_proto(struct station *s, const char *why)
{
	if (!s->why)
		s->why = why;
	return -EPROTO;
}
/* Daily: no key copy outlives its association. */
static void forget_keys(struct station *s)
{
	memzero_explicit(s->ptk_key, sizeof(s->ptk_key));
	memzero_explicit(s->gtk_key, sizeof(s->gtk_key));
	s->gtk_have = 0;
}
static void link_down(struct station *s, u16 reason, bool local)
{
	if (wcn_daily && (s->connected || s->connecting)) {
		s->link_ends++;
		dev_info(&s->control->pdev->dev,
			 "association %u %s: reason %u local %d; TX posted=%u returned=%u out=%u\n",
			 s->assocs, s->connected ? "ended" : "attempt ended",
			 reason, local, s->tx_posts, s->tx_returns,
			 wcn_tx_out(&s->txp));
	}
	if (wcn_daily)
		forget_keys(s);
	netif_carrier_off(s->wdev.netdev);
	if (s->connected)
		cfg80211_disconnected(s->wdev.netdev, reason, NULL, 0, local,
				      GFP_KERNEL);
	else if (s->connecting)
		cfg80211_connect_result(s->wdev.netdev, s->bssid, NULL, 0, NULL,
					0, WLAN_STATUS_UNSPECIFIED_FAILURE,
					GFP_KERNEL);
	spin_lock_bh(&s->dp_lock);
	s->connected = s->connecting = s->ptk = s->gtk = false;
	s->lut = 0;
	if (wcn_daily)
		datapath_link_reset(s);
	spin_unlock_bh(&s->dp_lock);
}
/* Daily, cdba942 cfg80211.c sprdwl_scan_done and sprdwl_scan_timeout:
 * event 130 type 1 (SPRDWL_SCAN_DONE) completes the pending scan; abort,
 * error and any other type abort it. No pending scan: nothing to do.
 */
static void scan_finish(struct station *s, bool aborted, int type)
{
	struct cfg80211_scan_info info = { .aborted = aborted };

	if (!s->scan_req) {
		s->scan_stray++;
		return;
	}
	cfg80211_scan_done(s->scan_req, &info);
	s->scan_req = NULL;
	if (aborted)
		s->scans_aborted++;
	dev_info(&s->control->pdev->dev, "scan %u %s (type %d), %u BSS frames\n",
		 s->scans, aborted ? "aborted" : "done", type, s->scan_frames);
}
/* Daily, cdba942 cmdevt.c sprdwl_event_frame type 4 and cfg80211.c
 * sprdwl_report_scan_result: channel, signal, reserved, BSSID, LE16
 * length, then the beacon or probe response. The channel must be one
 * this wiphy registered. Frames without a pending scan, of another type
 * or on another channel are counted and dropped, as the vendor does.
 */
static int scan_frame(struct station *s, const u8 *p, size_t n)
{
	struct wiphy *w = s->wdev.wiphy;
	struct ieee80211_channel *ch;
	struct cfg80211_bss *bss;
	unsigned int len;
	int ret = wcn_scan_bss(p, n, &len);

	if (ret < 0)
		return fullmac_proto(s, "event 131 body");
	if (ret || !s->scan_req) {
		s->scan_stray++;
		return 0;
	}
	ch = ieee80211_get_channel(w, ieee80211_channel_to_frequency(p[1],
		p[1] <= 14 ? NL80211_BAND_2GHZ : NL80211_BAND_5GHZ));
	if (!ch || ch->flags & IEEE80211_CHAN_DISABLED) {
		s->scan_stray++;
		return 0;
	}
	bss = cfg80211_inform_bss_frame(w, ch, (struct ieee80211_mgmt *)(p + 12),
					len, (s8)p[2] * 100, GFP_KERNEL);
	if (bss) {
		cfg80211_put_bss(w, bss);
		s->scan_frames++;
	}
	return 0;
}
/* Daily event 245 (cdba942 if_sc2355.c sprdwl_event_sta_lut, tx-ba.h):
 * the firmware's station table. The AP's entry carries this station's
 * data; its UPD or DEL ends the block-ack sessions (peer_entry_delba).
 * Every other body is one the vendor ignores or keeps for another
 * context; it is counted and logged here, never a station failure
 * (one during CLOSE ended the station with -71). The lines give
 * the fields, never the address.
 */
static const char *const lut_effects[] = {
	[WCN_LUT_IGNORE] = "ignored", [WCN_LUT_SET] = "entry set",
	[WCN_LUT_RESET] = "entry updated, sessions ended",
	[WCN_LUT_CLEAR] = "entry deleted",
};
static int lut_event(struct station *s, const u8 *p, size_t n)
{
	struct wcn_lut_event ev;
	enum wcn_lut_effect e;
	bool same_peer, ip;

	s->lut_events++;
	if (wcn_lut_parse(p, n, &ev)) {
		s->lut_ignored++;
		if (s->lut_logged++ < 16)
			dev_info(&s->control->pdev->dev,
				 "LUT event: %zu body bytes, ignored\n", n);
		return 0;
	}
	spin_lock_bh(&s->dp_lock);
	same_peer = ether_addr_equal(ev.ra, s->peer);
	e = wcn_lut_effect(&ev, CTX(s), s->lut);
	switch (e) {
	case WCN_LUT_CLEAR:
		datapath_link_reset(s);
		s->lut = 0;
		break;
	case WCN_LUT_RESET:
		ip = s->txba.ip;
		datapath_link_reset(s);
		s->txba.ip = ip;
		fallthrough;
	case WCN_LUT_SET:
		/* ADD_LUT_INDEX: tx_num and ba_tx_done_map start again;
		 * ip_acquired stays (only DEL clears the entry).
		 */
		s->lut = ev.index;
		ether_addr_copy(s->peer, ev.ra);
		s->txba.tx_num = 0;
		s->txba.done = s->txba.want = 0;
		s->txba.ht = ev.ht;
		break;
	default:
		s->lut_ignored++;
		break;
	}
	spin_unlock_bh(&s->dp_lock);
	if (s->lut_logged++ < 16)
		dev_info(&s->control->pdev->dev,
			 "LUT event: ctx %u action %u index %u ht %u vht %u, %zu body bytes, %s peer, station ctx %u: %s\n",
			 ev.ctx, ev.action, ev.index, ev.ht, ev.vht, n,
			 same_peer ? "same" : "other", CTX(s), lut_effects[e]);
	return 0;
}
static int event(struct station *s, const u8 *p, size_t n)
{
	u8 id;
	if (wcn_hdr_framed(p, n, WCN_HDR_EVENT))
		return fullmac_proto(s, "event header");
	n = get_unaligned_le16(p + 2);
	id = p[1];
#ifdef WCN_SLEEP
	if (id == WCN_EVENT_SUSPEND_RESUME) {
		/* cdba942 sprdwl_event_suspend_resume: LE32 status; 1 after
		 * the resume ends the vendor's TX hold. Recorded only: this
		 * sends TX at once after the resume command.
		 */
		dev_info(&s->control->pdev->dev,
			 "sleep: firmware SUSPEND_RESUME event, status %d, ctx %u\n",
			 n >= 16 ? (int)get_unaligned_le32(p + 12) : -1, p[0] >> 5);
		return 0;
	}
#endif
	if (id == WCN_EVENT_COEX_BT) {
		/* WIFI_EVENT_COEX_BT_ON_OFF: 4.14 PCIe sprdwl stores the action
		 * and never uses it (coex_bt_on forced 0). Record it only.
		 */
		if (n > 12)
			dev_info_ratelimited(&s->control->pdev->dev,
				"coex event: BT %s\n", p[12] ? "on" : "off");
		return 0;
	}
	if (id != 245 && id != 129 && id != 128 && id != 249 && id != 243 &&
	    !(wcn_daily && (id == 130 || id == 131))) {
		if (!test_and_set_bit(id, s->info_seen))
			dev_info_ratelimited(&s->control->pdev->dev,
				"ignored station event id=%u plen=%zu\n", id, n);
		return 0;
	}
	if (!test_and_set_bit(id, s->info_seen))
		dev_info_ratelimited(&s->control->pdev->dev,
			"station event id=%u plen=%zu\n", id, n);
	if (p[0] >> 5 != CTX(s) && id != 245)
		return fullmac_proto(s, "event context");
	p += 12;
	n -= 12;
	if (id == 249) {
		/* The vendor driver uses nine LE32 counters for diagnostics only. */
		if (n < 36)
			return fullmac_proto(s, "event 249 length");
		dev_dbg_ratelimited(&s->control->pdev->dev,
			"WFD tp=%u sum=%u lost=%u/%u/%u/%u frame=%u clear=%u cycles=%u\n",
			get_unaligned_le32(p), get_unaligned_le32(p + 4),
			get_unaligned_le32(p + 8), get_unaligned_le32(p + 12),
			get_unaligned_le32(p + 16), get_unaligned_le32(p + 20),
			get_unaligned_le32(p + 24), get_unaligned_le32(p + 28),
			get_unaligned_le32(p + 32));
		return 0;
	}
	if (id == 243) {
		struct wcn_ba_event ev;

		if (wcn_ba_parse(p, n, &ev))
			return fullmac_proto(s, "event 243 body");
		s->ba_events[min_t(u8, ev.type, 7)]++;
		if (s->ba_logged++ < 8)
			dev_info(&s->control->pdev->dev,
				 "BA event type=%u tid=%u lut-match=%d start=%u win=%u\n",
				 ev.type, ev.tid, ev.lut == s->lut,
				 ev.win_start, ev.win_size);
		/* Daily: cdba942 reorder.c accepts the session and reorders
		 * (datapath_ba_event). Stage 5 has no reorder buffer and
		 * answers ADDBA_REQ with success 0, as the vendor does when
		 * it cannot create one.
		 */
		if (wcn_daily) {
			datapath_ba_event(s, &ev);
		} else if (ev.type == WCN_BA_ADDBA_REQ && ev.lut == s->lut &&
			   s->connected) {
			s->ba_pending = true;
			s->ba_tid = ev.tid;
		}
		return 0;
	}
	if (wcn_daily && id == 130) {
		if (n < 1)
			return fullmac_proto(s, "event 130 length");
		scan_finish(s, p[0] != 1, p[0]);
		return 0;
	}
	if (wcn_daily && id == 131)
		return scan_frame(s, p, n);
	if (wcn_daily && id == 245)
		return lut_event(s, p, n);
	if (id == 245) {
		if (n != 11 || p[0] != CTX(s) || p[2] < 6 || p[2] > 31 ||
		    p[1] > 2)
			return fullmac_proto(s, "event 245 body");
		spin_lock_bh(&s->dp_lock);
		s->lut = p[1] ? p[2] : 0;
		ether_addr_copy(s->peer, p + 3);
		spin_unlock_bh(&s->dp_lock);
		return 0;
	}
	if (id == 129) {
		if (n != 2 && n != 4)
			return fullmac_proto(s, "event 129 length");
		link_down(s, get_unaligned_le16(p), s->local_disc);
		complete(&s->start);
		return 0;
	}
	if (wcn_daily && id == 128 && !s->connecting) {
		/* After a local disconnect of the attempt (cfg80211 has given it
		 * up; event 129 follows). cdba942: "Unexpected event".
		 */
		dev_info(&s->control->pdev->dev,
			 "connect event status %u while not connecting: ignored\n",
			 n ? p[0] : 255);
		return 0;
	}
	if (id == 128 && s->connecting && n >= 3) {
		const u8 *ie[3];
		size_t len[3];
		int i;
		if (p[0] == 1) {
			cfg80211_connect_result(
				s->wdev.netdev, s->bssid, NULL, 0, NULL, 0,
				p[2] ?: WLAN_STATUS_UNSPECIFIED_FAILURE,
				GFP_KERNEL);
			s->connecting = false;
			if (!wcn_daily)
				return -ECONNREFUSED;
			/* A refused attempt ends only that attempt. */
			dev_info(&s->control->pdev->dev,
				 "association %u refused: status %u\n",
				 s->assocs, p[2]);
			return 0;
		}
		if (p[0] != 0 || n < 9 ||
		    p[7] != (wcn_daily ? s->assoc_chan->hw_value :
					 s->chan.hw_value) ||
		    !ether_addr_equal(s->bssid, p + 1))
			return fullmac_proto(s, "event 128 channel or BSSID");
		p += 9;
		n -= 9;
		for (i = 0; i < 3; i++) {
			if (n < 2)
				return fullmac_proto(s, "event 128 IE length");
			len[i] = get_unaligned_le16(p);
			if (len[i] > n - 2)
				return fullmac_proto(s, "event 128 IE bounds");
			ie[i] = p + 2;
			p += 2 + len[i];
			n -= 2 + len[i];
		}
		if (n)
			return fullmac_proto(s, "event 128 trailing bytes");
		spin_lock_bh(&s->dp_lock);
		s->connecting = false;
		s->connected = true;
		spin_unlock_bh(&s->dp_lock);
		cfg80211_connect_result(s->wdev.netdev, s->bssid, ie[0], len[0],
					ie[1], len[1], WLAN_STATUS_SUCCESS,
					GFP_KERNEL);
		netif_carrier_on(s->wdev.netdev);
		if (wcn_daily)
			dev_info(&s->control->pdev->dev,
				 "association %u: connected, %u MHz\n",
				 s->assocs, s->assoc_chan->center_freq);
		return 0;
	}
	return fullmac_proto(s, "event unexpected here");
}
/* Port 1 in daily: events here; RX and address lists under dp_lock,
 * the frames they deliver handed to the stack afterwards.
 */
static int port1_message(struct station *s, u8 *p, int n)
{
	int ret;

	if (!wcn_daily || (p[0] & 7) == 1)
		return fullmac_message(s, p, n);
	spin_lock_bh(&s->dp_lock);
	ret = fullmac_message(s, p, n);
	spin_unlock_bh(&s->dp_lock);
	datapath_flush_rx(s);
	return ret;
}
/* port 0/1/2 = channel 7/9/11. Header type only; no bodies. */
void fullmac_count_port(struct station *s, unsigned int port, const u8 *p,
			int n)
{
	if (n < 1)
		return;
	s->port_msgs[port][(p[0] & 15) == 12 ? 8 : p[0] & 7]++;
	/* Replies and events with the resume bit (station-rx.h). */
	if (!port && WCN_HDR_TYPE(p[0]) <= WCN_HDR_EVENT &&
	    (p[0] & WCN_HDR_RESUME) && n >= 2 && s->resume_bit++ < 8)
		dev_info(&s->control->pdev->dev,
			 "%s %u with the resume bit (header byte %02x), command %u\n",
			 WCN_HDR_TYPE(p[0]) ? "event" : "reply", p[1], p[0],
			 s->cmd_id);
}

/* Channel 7 stays posted. Events can precede the response, even to KEY.
 * CTX is the header context (0 for SET_REGDOM, cdba942 SPRDWL_MODE_NONE).
 * Daily waits as long as cdba942 cmdevt.h: CMD_WAIT_TIMEOUT 3 s,
 * CMD_SCAN_WAIT_TIMEOUT 9 s for SCAN; PAYLOAD and STATE, when given,
 * receive the reply body length and its leading LE32 (0 if shorter).
 */
static int command_ctx(struct station *s, u8 ctx, u8 id, const u8 *body,
		       size_t size, size_t *payload, u32 *state, u8 *reply,
		       size_t reply_cap)
{
	struct wcn_transport *t = HIF(s);
	u8 *tx = wcn_buf(t, 0), *rx = wcn_buf(t, 1);
	unsigned long until = jiffies + msecs_to_jiffies(
		!wcn_daily ? 800 : id == 11 ? 9000 : 3000);
	u32 stamp = ++s->control->stamp;
	enum wcn_wait kind;
	int n, ret;
	if (size + 12 > WCN_TX_MAX)
		return -EMSGSIZE;
	s->cmd_id = id;
	memset(tx, 0, 12);
	tx[0] = 16 | ctx << 5;
	tx[1] = id;
	put_unaligned_le16(size + 12, tx + 2);
	put_unaligned_le32(stamp, tx + 4);
	memcpy(tx + 12, body, size);
	wcn_post(t, 0, size + 12);
	n = wcn_reap(t, 0, true);
	if (n < 0)
		return fullmac_fail(s, n, "command send (port 0 reap)");
	memzero_explicit(tx, size + 12);
	do {
		n = wcn_reap(t, 1, true);
		if (n == -ETIMEDOUT && wcn_daily && time_before(jiffies, until))
			continue;
		if (n < 0)
			return fullmac_fail(s, n, "command wait (port 1 reap)");
		if (n < 1 || n > RX_CAP)
			return fullmac_fail(s, -EPROTO, "command wait (port 1 length)");
		fullmac_count_port(s, 0, rx, n);
		kind = wcn_wait_class(rx, n, WCN_RX_MAX, ctx, id, stamp);
		if (kind == WCN_WAIT_EVENT) {
			const char *why = s->why;

			s->why = NULL;
			ret = event(s, rx, n);
			/* Daily, as cdba942 sprdwl_rx_event_process: an event
			 * that arrives during a command wait never ends the
			 * wait; one this station refuses is logged and
			 * dropped (an event during POWER_SAVE).
			 */
			if (ret == -EPROTO && wcn_daily) {
				if (s->wait_dropped++ < 8)
					dev_info(&s->control->pdev->dev,
						 "command %u: event refused during the wait (%s), dropped, n=%d header=%*ph\n",
						 id, s->why ?: "?", n,
						 min(n, 12), rx);
				s->why = NULL;
				ret = 0;
			}
			s->why = s->why ?: why;
			if (ret)
				return fullmac_fail(s, ret,
						    "command wait (port 1 event)");
			wcn_post(t, 1, 0);
			continue;
		}
		if (kind == WCN_WAIT_OTHER) {
			ret = port1_message(s, rx, n);
			if (ret)
				return fullmac_fail(s, ret,
						    "command wait (port 1 message)");
			wcn_post(t, 1, 0);
			continue;
		}
		if (kind == WCN_WAIT_BAD)
			return fullmac_fail(s, -EPROTO, "command reply header");
		if (kind == WCN_WAIT_MISMATCH) {
			if (!wcn_daily)
				return fullmac_fail(s, -EPROTO,
					    "command reply context, id or stamp");
			/* Daily, cdba942 cmdevt.c sprdwl_rx_rsp_process: a
			 * reply that does not match the waiting command
			 * ("recv mismatched rsp") is logged and dropped.
			 */
			s->reply_mismatch++;
			dev_info_ratelimited(&s->control->pdev->dev,
				"command %u: mismatched reply id %u ctx %u stamp %s, status %d: dropped\n",
				id, rx[1], rx[0] >> 5,
				get_unaligned_le32(rx + 4) == stamp ? "same" : "other",
				(s8)rx[8]);
			wcn_post(t, 1, 0);
			continue;
		}
		if (wcn_daily)
			dev_info_ratelimited(&s->control->pdev->dev, "station cmd %u dma=%d plen=%u status=%d\n",
					     id, n, get_unaligned_le16(rx + 2), (s8)rx[8]);
		else
			dev_info(&s->control->pdev->dev, "station cmd %u dma=%d plen=%u status=%d\n",
				 id, n, get_unaligned_le16(rx + 2), (s8)rx[8]);
		/* Daily, cdba942 sprdwl_cmd_send_recv: a SCAN the firmware
		 * refuses fails that scan only (fullmac_daily_scan).
		 */
		if (rx[8] && wcn_daily &&
		    (id == 11 || id == WCN_CMD_ADDBA_REQ || WCN_SOFT_STATUS(id))) {
			wcn_post(t, 1, 0);
			return -EREMOTEIO;
		}
		if (rx[8])
			return fullmac_fail(s, -EREMOTEIO, "command status");
		if (payload) {
			*payload = get_unaligned_le16(rx + 2) - 12;
			*state = *payload >= 4 ? get_unaligned_le32(rx + 12) : 0;
			if (reply)
				memcpy(reply, rx + 12, min(*payload, reply_cap));
		}
		wcn_post(t, 1, 0);
		return 0;
	} while (time_before(jiffies, until));
	return fullmac_fail(s, -ETIMEDOUT, "command wait (timeout)");
}
static int command(struct station *s, u8 id, const u8 *body, size_t size)
{
	return command_ctx(s, CTX(s), id, body, size, NULL, NULL, NULL, 0);
}
/* Stage 5: one address list on port 2 (channel 10), and its TX
 * completion waited for. Daily pushes lists from NAPI (datapath.c).
 */
static int send_list(struct station *s, int bytes)
{
	int n;

	wcn_post(HIF(s), 2, bytes);
	n = wcn_reap(HIF(s), 2, true);
	/* This releases ONLY the list, never the referenced packet slots. */
	if (n < 0 && !s->why)
		s->why = "address list send (port 2 reap)";
	return n < 0 ? n : 0;
}
/* cdba942 mm.c mm_w_addr_buf: an address list goes out only when it holds
 * SPRDWL_MAX_ADD_MH_BUF_ONCE entries; a partial list waits for more
 * returned buffers. Header 0x0c (type 4, reserv 1), TLV type 0, count.
 * Daily: datapath_refill.
 */
static int refill(struct station *s)
{
	u8 *p = wcn_buf(HIF(s), 2);
	int i, ret;
	if (wcn_daily)
		return datapath_refill(s);
	while (s->rx_npending >= RX_BATCH) {
		p[0] = 12;
		p[1] = 0;
		p[2] = RX_BATCH;
		for (i = 0; i < RX_BATCH; i++) {
			unsigned int k = s->rx_pending[i];
			u64 a;
			u8 *buf = wcn_packet(HIF(s), true, k, &a);
			memset(buf, 0, RX_CAP);
			put5(p + 3 + 5 * i, a);
			wcn_set(s->rx_posted, k);
		}
		s->rx_npending -= RX_BATCH;
		memmove(s->rx_pending, s->rx_pending + RX_BATCH,
			s->rx_npending * sizeof(s->rx_pending[0]));
		ret = send_list(s, 3 + 5 * RX_BATCH);
		if (ret)
			return ret;
		s->rx_lists++;
		s->rx_addrs += RX_BATCH;
	}
	return 0;
}
/* cdba942 cfg80211.c sprdwl_init_fw: right after a successful OPEN,
 * sprdwl_mm_fill_all_buffer posts SPRDWL_MAX_MH_BUF buffers. The vendor
 * RX ports 9/11 always have buffers posted; post them here as well
 * (daily: 100 descriptors each, datapath_open).
 */
int fullmac_open(struct station *s)
{
	int i, ret;
	mutex_lock(&s->lock);
	if (wcn_daily) {
		ret = datapath_open(s);
	} else {
		wcn_tx_pool_init(&s->txp);
		wcn_packet(HIF(s), true, 0, &s->rx_base0);
		wcn_packet(HIF(s), false, 0, &s->tx_base0);
		for (i = 0; i < RX_SLOTS; i++)
			s->rx_pending[s->rx_npending++] = i;
		wcn_post(HIF(s), 3, 0);
		wcn_post(HIF(s), 4, 0);
		ret = refill(s);
	}
	s->rx_filled = !ret;
	dev_info(&s->control->pdev->dev,
		 "RX MH fill after OPEN: %u addresses in %u lists: %d\n",
		 s->rx_addrs, s->rx_lists, ret);
	mutex_unlock(&s->lock);
	return ret;
}
/* Count option 53 only, inside the advertised IPv4 and UDP lengths. */
static void count_dhcp(unsigned int counts[6], const u8 *eth, size_t n)
{
	const u8 *ip = eth + ETH_HLEN, *u, *p, *end;
	unsigned int ihl, len, udp;
	if (n < ETH_HLEN + 20 || get_unaligned_be16(eth + 12) != ETH_P_IP ||
	    ip[0] >> 4 != 4 || ip[9] != IPPROTO_UDP ||
	    (get_unaligned_be16(ip + 6) & 0x3fff))
		return;
	ihl = (ip[0] & 15) * 4;
	len = get_unaligned_be16(ip + 2);
	if (ihl < 20 || len > n - ETH_HLEN || len < ihl + 248)
		return;
	u = ip + ihl;
	if (!((get_unaligned_be16(u) == 67 && get_unaligned_be16(u + 2) == 68) ||
	      (get_unaligned_be16(u) == 68 && get_unaligned_be16(u + 2) == 67)))
		return;
	udp = get_unaligned_be16(u + 4);
	if (udp < 248 || udp > len - ihl || get_unaligned_be32(u + 244) != 0x63825363)
		return;
	end = u + udp;
	for (p = u + 248; p < end;) {
		u8 tag = *p++, size;
		if (!tag) continue;
		if (tag == 255 || p == end) break;
		size = *p++;
		if (size > end - p) break;
		if (tag == 53 && size == 1 && (*p == 1 || *p == 2 || *p == 3 || *p == 5)) {
			counts[*p]++;
			return;
		}
		p += size;
	}
}
/* One 802.3 frame to the stack: daily onto rx_out (NAPI hands it to
 * GRO, the worker to netif_rx), stage 5 to netif_rx at once.
 */
void fullmac_rx_out(struct station *s, struct sk_buff *skb, int group)
{
	const u8 *eth = skb->data;
	unsigned int len = skb->len;

	count_dhcp(s->dhcp[2], eth, len);
	if (get_unaligned_be16(eth + 12) == ETH_P_PAE)
		s->eap_rx++;
	if (get_unaligned_be16(eth + 12) == ETH_P_ARP)
		s->arp_rx++;
	s->rx_delivered++;
	s->rx_cast[!!group]++;
	s->wdev.netdev->stats.rx_packets++;
	s->wdev.netdev->stats.rx_bytes += len;
	skb->protocol = eth_type_trans(skb, s->wdev.netdev);
	if (wcn_daily)
		__skb_queue_tail(&s->rx_out, skb);
	else
		netif_rx(skb);
}
static void push_up(struct station *s, const u8 *eth, size_t len, int group)
{
	struct sk_buff *skb = netdev_alloc_skb_ip_align(s->wdev.netdev, len);

	if (!skb) {
		s->wdev.netdev->stats.rx_dropped++;
		return;
	}
	skb_put_data(skb, eth, len);
	fullmac_rx_out(s, skb, group);
}
/* The first A-MSDU subframes and fragments of an open, one line each:
 * which descriptor bits are set (station-rx.h wcn_rxd), no frame bytes.
 */
static void note_desc(struct station *s, const struct wcn_rxd *r, bool mh)
{
	if (r->amsdu)
		s->rx_amsdu++;
	if (r->frag || r->more_frag)
		s->rx_frags++;
	if (s->rx_desc_logged++ < 8)
		dev_info(&s->control->pdev->dev,
			 "RX %s desc: amsdu %d ampdu %d index %u first/last %d/%d frag %u more %d snap %d tid %u seq %u len %u cipher %u\n",
			 mh ? "MH" : "inline", r->amsdu, r->ampdu, r->index,
			 r->first_msdu, r->last_msdu, r->frag, r->more_frag,
			 r->snap, r->tid, r->seq, r->len, r->cipher);
}
/* MSDUS frames the replay check refused (rx_drop_pn): counted by kind
 * (station-rx.h wcn_rx_pn_drop_kind); the first 16 of an open, one line
 * each, with the PN distance below the last accepted PN of the key/TID
 * and the seq_num against the last accepted one. R is the descriptor of
 * a frame that did not pass a reorder buffer, NULL for an MPDU that did.
 * No frame bytes.
 */
void fullmac_note_pn_drop(struct station *s, const struct wcn_rxd *r,
			  int group, unsigned int tid, unsigned short seq,
			  u64 pn, u64 last_pn, unsigned int msdus, bool open)
{
	unsigned short last_seq = s->rx_seq[group][tid];
	int kind = wcn_rx_pn_drop_kind(last_pn, pn, last_seq, seq);

	s->rx_drop_pn += msdus;
	s->rx_pn_kind[kind] += msdus;
	if (s->rx_pn_logged++ >= 16)
		return;
	if (r)
		dev_info(&s->control->pdev->dev,
			 "RX PN drop %u: %s, group %d tid %u seq %u last %u (%u behind) pn %llu below the last, amsdu %d ampdu %d first/last %d/%d index %u frag %u open MPDU %d\n",
			 s->rx_pn_logged, wcn_rx_pn_drop_name(kind), group,
			 tid, seq, last_seq, wcn_seq_behind(last_seq, seq),
			 (unsigned long long)(last_pn - pn), r->amsdu, r->ampdu,
			 r->first_msdu, r->last_msdu, r->index, r->frag, open);
	else
		dev_info(&s->control->pdev->dev,
			 "RX PN drop %u: %s after reorder, tid %u seq %u last %u (%u behind) pn %llu below the last, %u MSDUs\n",
			 s->rx_pn_logged, wcn_rx_pn_drop_name(kind), tid, seq,
			 last_seq, wcn_seq_behind(last_seq, seq),
			 (unsigned long long)(last_pn - pn), msdus);
}
/* cdba942 mm.c mm_buffer_unlink, rx_msg_sc2355.c sprdwl_rx_process,
 * txrx.c sprdwl_rx_skb_process: every returned buffer is one MSDU, an
 * 802.3 frame of msdu_len bytes at msdu_offset. The MAC has split any
 * A-MSDU already (station-rx.h wcn_rxd); daily, its subframes pass the
 * per-MPDU replay check (wcn_rx_msdu_accept) and fragments are
 * reassembled (wcn_defrag_add). Without daily (stage 5) both are dropped
 * as before.
 *
 * An MH buffer lies in the uncached arena: after its done word, the two
 * descriptors are read in one copy and the frame in one copy into its
 * skb; every check after that reads the copies. An inline
 * message is already a copy (datapath.c dp_rx_port; stage 5 reads it
 * in place, as before).
 */
static int deliver(struct station *s, const u8 *buf, size_t size, bool mh)
{
	u8 head[2 * WCN_RXD_SIZE];
	const u8 *d = head + (mh ? WCN_RXD_SIZE : 0), *eth;
	struct wcn_defrag *whole = NULL;
	struct sk_buff *skb;
	struct wcn_rxd r;
	bool eap, frag, open;
	int group, ret;
	u64 last_pn;
	if (size < (mh ? 56 : 28) || size > RX_CAP)
		return fullmac_proto(s, "RX descriptor length");
	if (mh && !(get_unaligned_le32(buf + WCN_RXD_SIZE + 20) & BIT(31)))
		return fullmac_proto(s, "RX data_write_done clear");
	dma_rmb();
	memcpy(head, buf, mh ? 2 * WCN_RXD_SIZE : WCN_RXD_SIZE);
	wcn_rxd_decode(d, &r);
	frag = r.frag || r.more_frag;
	if (r.ctx != CTX(s) || wcn_rxd_bounds(&r, size, mh))
		return fullmac_proto(s, "RX descriptor context, offset or length");
	skb = netdev_alloc_skb_ip_align(s->wdev.netdev, r.len);
	if (skb)
		skb_put_data(skb, buf + r.offset, r.len);
	eth = skb ? skb->data : NULL;
	if (skb && !r.frag)
		count_dhcp(s->dhcp[1], eth, r.len);
	if (mh)
		s->rx_mh++;
	else {
		s->rx_inline++;
		s->rx_type[(d[0] & 7) == 3]++;
	}
	if (!mh && d[8] > 1) {
		kfree_skb(skb);
		return -EOPNOTSUPP; /* compound inline RX not enabled */
	}
	if (r.amsdu || frag)
		note_desc(s, &r, mh);
	if (!wcn_daily && (r.amsdu || frag)) {
		s->rx_drop_frag++;
		goto free; /* stage 5: no defrag, no A-MSDU */
	}
	if (!skb)
		goto drop;
	group = is_multicast_ether_addr(eth);
	eap = !r.frag && get_unaligned_be16(eth + 12) == ETH_P_PAE;
	if (!s->connected || (!eap && !(group ? s->gtk : s->ptk))) {
		s->rx_drop_state++;
		goto free;
	}
	if (!eap || r.cipher != 3) {
		if (r.cipher != WCN_HW_CCMP) {
			s->rx_drop_cipher++;
			goto free;
		}
	} else if (frag) {
		/* Never reassemble a frame that arrived in the clear. */
		s->rx_drop_frag++;
		goto free;
	} else {
		fullmac_rx_out(s, skb, group);
		return 0;
	}
	/* pn_reset is set only by a daily rekey (key()). */
	last_pn = s->pn[group][r.tid];
	open = s->amsdu[group][r.tid].open;
	if (frag) {
		s->amsdu[group][r.tid].open = false;
		ret = wcn_defrag_add(s->defrag, &s->defrag_clock, group, &r,
				     eth, &s->pn[group][r.tid],
				     &s->pn_reset[group][r.tid], &whole);
		consume_skb(skb);
		if (ret == WCN_FRAG_REPLAY || ret == WCN_FRAG_DROP) {
			if (ret == WCN_FRAG_REPLAY)
				fullmac_note_pn_drop(s, &r, group, r.tid, r.seq,
						     r.pn, last_pn, 1, open);
			else
				s->rx_drop_frag++;
			goto drop;
		}
		s->rx_seq[group][r.tid] = r.seq;
		if (ret == WCN_FRAG_HELD)
			return 0;
		s->rx_defrag++;
		push_up(s, whole->buf, whole->len, group);
		return 0;
	}
	/* Daily, inside a block-ack session: the reorder buffer, then the
	 * replay check per MPDU in sequence order (datapath_reorder).
	 */
	if (datapath_reorder(s, &r, group, skb))
		return 0;
	ret = wcn_rx_msdu_accept(&s->pn[group][r.tid],
				 &s->pn_reset[group][r.tid],
				 &s->amsdu[group][r.tid], &r);
	if (!ret) {
		fullmac_note_pn_drop(s, &r, group, r.tid, r.seq, r.pn, last_pn,
				     1, open);
		goto free;
	}
	s->rx_seq[group][r.tid] = r.seq;
	if (ret == 2)
		s->rx_amsdu_joined++;
	fullmac_rx_out(s, skb, group);
	return 0;
free:
	kfree_skb(skb);
drop:
	s->wdev.netdev->stats.rx_dropped++;
	return 0;
}
int fullmac_message(struct station *s, u8 *p, int n)
{
	struct wcn_returns *returns = &s->returns;
	bool rx;
	int i, ret;
	if (n < 1)
		return fullmac_proto(s, "message empty");
	if ((p[0] & 7) == 1)
		return event(s, p, n);
	/* cdba942 txrx.c sprdwl_rx_data_process is empty: type 2 is not
	 * delivered on PCIe. Count it only. */
	if ((p[0] & 7) == 2) {
		s->rx_type[0]++;
		return 0;
	}
	if ((p[0] & 7) == 3)
		return deliver(s, p, n, false);
	rx = p[0] & 8;
	{
		const struct wcn_pool rxp = { s->rx_base0, WCN_RX_STRIDE,
					      RX_SLOTS, s->rx_posted };
		const struct wcn_pool txp = { s->tx_base0, WCN_TX_STRIDE,
					      TX_SLOTS, s->txp.busy };

		ret = wcn_decode_returns(p, n, &rxp, &txp, returns);
	}
	if (ret)
		return fullmac_proto(s, rx ? "RX return list" : "TX return list");
	if (!rx)
		return datapath_tx_returns(s, returns);
	for (i = 0; i < returns->nr; i++) {
		u64 addr;
		ret = deliver(s,
			      wcn_packet(HIF(s), true, returns->slot[i], &addr),
			      RX_CAP, true);
		if (ret)
			return ret;
	}
	for (i = 0; i < returns->nr; i++) {
		wcn_clear(s->rx_posted, returns->slot[i]);
		s->rx_pending[s->rx_npending++] = returns->slot[i];
	}
	s->rx_returns += returns->nr;
	s->rx_free += returns->free;
	s->rx_request += returns->request;
	if (returns->flush) {
		/* mm_flush_buffer: the firmware gave up every posted buffer.
		 * The vendor frees them all and refills only at next OPEN. */
		s->rx_flush += returns->flush;
		memset(s->rx_posted, 0, sizeof(s->rx_posted));
		s->rx_npending = 0;
		if (wcn_daily)
			dev_warn(&s->control->pdev->dev,
				 "RX MH flush: all buffers released; no MH RX until the next open\n");
		return 0;
	}
	/* Daily, cdba942 rx_msg_sc2355.c sprdwl_mm_fill_buffer: no refill
	 * while the mode closes ("mode closing, don't fill rx buffer"); the
	 * returned buffers wait in rx_pending.
	 */
	if (wcn_daily && s->stopping)
		return 0;
	return refill(s);
}
/* cdba942 tx_msg_sc2355.c: send ARP and DHCP via TX_DATA. This
 * trial requests only an IPv4 lease. Inspect the bounded Ethernet copy.
 */
bool fullmac_data2cmd(const u8 *eth, size_t len)
{
	const u8 *ip = eth + ETH_HLEN;
	u16 proto = get_unaligned_be16(eth + 12);
	u8 ihl;

	if (proto == ETH_P_ARP || proto == ETH_P_PAE)
		return true;
	if (proto != ETH_P_IP || len < ETH_HLEN + 20 || ip[0] >> 4 != 4 ||
	    ip[9] != IPPROTO_UDP || (get_unaligned_be16(ip + 6) & 0x3fff))
		return false;
	ihl = (ip[0] & 15) * 4;
	if (ihl < 20 || len < ETH_HLEN + ihl + 8)
		return false;
	return get_unaligned_be16(ip + ihl) == 68 ||
	       get_unaligned_be16(ip + ihl) == 67;
}
/* The 16-byte TX header (cdba942 tx_msdu_dscr) for a frame in TX buffer
 * A, then the frame: TYPE 2 for the data path, 0 for TX_DATA.
 */
static int tx_header(struct station *s, u8 *p, u64 a, struct sk_buff *skb,
		     u8 type)
{
	put5(p, a);
	memset(p + 5, 0, 11);
	p[5] = CTX(s) << 5 | type;
	p[6] = 11;
	p[7] = skb->protocol == htons(ETH_P_ARP) ? 4 : 0;
	put_unaligned_le16(skb->len, p + 8);
	p[11] = s->lut;
	return skb_copy_bits(skb, 0, p + 16, skb->len);
}
static bool tx_allowed(struct station *s, struct sk_buff *skb)
{
	bool eap = skb->protocol == htons(ETH_P_PAE);

	return s->connected && s->lut && ether_addr_equal(s->bssid, s->peer) &&
	       (eap || s->ptk) && skb->len >= ETH_HLEN &&
	       skb->len <= ETH_FRAME_LEN;
}
/* One ARP, EAPOL or DHCP frame by TX_DATA (command 72), built in TX
 * buffer P at bus address A (the header names it) and sent from there.
 */
static int send_tx_data(struct station *s, struct sk_buff *skb, u8 *p, u64 a)
{
	bool eap = skb->protocol == htons(ETH_P_PAE);
	unsigned int req = s->dhcp[0][3], ack = s->dhcp[0][5];
	int ret;

	if (tx_header(s, p, a, skb, 0))
		return -EFAULT;
	count_dhcp(s->dhcp[0], p + 16, skb->len);
	ret = command(s, 72, p, 16 + skb->len);
	/* cdba942 sprdwl_xmit_data2cmd_wq: a DHCP REQUEST or ACK sent
	 * marks the peer ip_acquired (prepare_addba).
	 */
	if (!ret && wcn_daily &&
	    (s->dhcp[0][3] != req || s->dhcp[0][5] != ack)) {
		spin_lock_bh(&s->dp_lock);
		s->txba.ip = true;
		spin_unlock_bh(&s->dp_lock);
	}
	if (!ret && skb->protocol == htons(ETH_P_ARP))
		s->arp_tx++;
	if (!ret && eap)
		s->eap_tx++;
	if (!ret) {
		s->cmd_frames++;
		s->wdev.netdev->stats.tx_packets++;
		s->wdev.netdev->stats.tx_bytes += skb->len;
	}
	return ret;
}
/* Daily: the worker sends the command-path frames that xmit queued, in
 * the TX buffer that no list uses (tx-push.h WCN_TX_CMD_SLOT).
 */
static int send_cmd_frame(struct station *s, struct sk_buff *skb)
{
	u64 a;
	u8 *p;
	int ret;

	if (!tx_allowed(s, skb)) {
		s->wdev.netdev->stats.tx_dropped++;
		return 0;
	}
	p = wcn_packet(HIF(s), false, WCN_TX_CMD_SLOT, &a);
	ret = send_tx_data(s, skb, p, a);
	if (ret == -EFAULT) {
		s->wdev.netdev->stats.tx_dropped++;
		return 0;
	}
	return ret;
}
/* Stage 5: one frame, one address list, its TX completion waited for. */
static int transmit(struct station *s, struct sk_buff *skb)
{
	u64 a;
	u8 *p, *list = wcn_buf(HIF(s), 2);
	int ret, k;

	if (!tx_allowed(s, skb))
		goto drop;
	k = wcn_tx_get(&s->txp);
	if (k < 0)
		goto drop;
	p = wcn_packet(HIF(s), false, k, &a);
	if (skb_copy_bits(skb, 0, p + 16, skb->len)) {
		wcn_tx_put(&s->txp, k);
		goto drop;
	}
	if (fullmac_data2cmd(p + 16, skb->len)) {
		ret = send_tx_data(s, skb, p, a);
		wcn_tx_put(&s->txp, k);
		return ret == -EFAULT ? 0 : ret;
	}
	tx_header(s, p, a, skb, 2);
	list[0] = 0x14 | CTX(s) << 5;
	list[1] = 7;
	list[2] = 0x80;
	put_unaligned_le16(1, list + 3);
	put_unaligned_le16(0, list + 5);
	put5(list + 7, a);
	s->tx_posts++;
	s->tx_deadline[k] = jiffies + msecs_to_jiffies(2000);
	ret = send_list(s, 12);
	if (!ret) {
		s->wdev.netdev->stats.tx_packets++;
		s->wdev.netdev->stats.tx_bytes += skb->len;
	}
	return ret;
drop:
	s->wdev.netdev->stats.tx_dropped++;
	return 0;
}
/* Stage 5: one pass over the receive ports 1 (channel 7), 3 and 4
 * (channels 9 and 11) without waiting: 1 if one held a message, 0 if
 * none, or the station failure.
 */
static int drain_ports(struct station *s)
{
	static const char *const where[] = {
		NULL, "port 1 (channel 7)", NULL, "port 3 (channel 9)",
		"port 4 (channel 11)" };
	int i, n, ret, progress = 0;

	for (i = 1; i < 5; i++) {
		if (i == 2)
			continue;
		n = wcn_reap(HIF(s), i, false);
		if (n == -EAGAIN)
			continue;
		if (n < 0)
			return fullmac_fail(s, n, where[i]);
		progress = 1;
		fullmac_count_port(s, i == 1 ? 0 : i - 2, wcn_buf(HIF(s), i), n);
		ret = fullmac_message(s, wcn_buf(HIF(s), i), n);
		if (ret)
			return fullmac_fail(s, ret, where[i]);
		wcn_post(HIF(s), i, 0);
	}
	return progress;
}
/* Stage 5 worker: every 2 ms, one pass over the receive ports, the ADDBA
 * decline, one frame.
 */
static void poll(struct work_struct *work)
{
	struct station *s =
		container_of(to_delayed_work(work), struct station, poll);
	int i, ret;
	struct sk_buff *skb;
	mutex_lock(&s->lock);
	if (s->stopping || s->error)
		goto out;
	ret = drain_ports(s);
	if (ret < 0)
		goto out;
	if (s->ba_pending) {
		u8 rsp[9] = { 1, s->ba_tid };

		s->ba_pending = false;
		if (s->control->api[68] == 1 && s->connected) {
			ether_addr_copy(rsp + 2, s->peer);
			ret = command(s, 68, rsp, sizeof(rsp));
			if (ret)
				goto out;
			s->ba_declined++;
		}
	}
	for (i = 0; i < TX_SLOTS && !s->txc_sampled; i++)
		if (wcn_test(s->txp.busy, i) &&
		    time_after(jiffies, s->tx_deadline[i])) {
			dev_info(&s->control->pdev->dev, "aged TXC slot=%d out=%u\n",
				 i, wcn_tx_out(&s->txp));
			wcn_txc_snapshot(HIF(s));
			s->txc_sampled = true;
		}
	if (wcn_tx_out(&s->txp) < STAGE5_TX_SLOTS &&
	    (skb = skb_dequeue(&s->queue))) {
		ret = transmit(s, skb);
		dev_kfree_skb(skb);
		if (ret) {
			fullmac_fail(s, ret, "transmit");
			goto out;
		}
	}
	schedule_delayed_work(&s->poll, msecs_to_jiffies(2));
out:
	mutex_unlock(&s->lock);
}
/* Daily: ADDBA responses (cdba942 reorder.c send_addba_rsp: success 1
 * when the session exists) and DELBA of sessions that gave up
 * (send_delba), command 68 each.
 */
static int ba_commands(struct station *s)
{
	u16 rsp, ok, delba;
	int ret, tid;

	spin_lock_bh(&s->dp_lock);
	rsp = s->ba_rsp;
	ok = s->ba_rsp_ok;
	delba = s->delba_req;
	s->ba_rsp = s->delba_req = 0;
	spin_unlock_bh(&s->dp_lock);
	if (s->control->api[68] != 1 || !s->connected)
		return 0;
	for (tid = 0; tid < 16; tid++) {
		u8 body[9] = { 1, tid };

		if (!(rsp & BIT(tid)))
			continue;
		ether_addr_copy(body + 2, s->peer);
		body[8] = !!(ok & BIT(tid));
		ret = command(s, 68, body, sizeof(body));
		if (ret)
			return ret;
		if (body[8])
			s->ba_accepted++;
		else
			s->ba_declined++;
	}
	for (tid = 0; tid < WCN_RO_TIDS; tid++) {
		u8 body[9] = { 2, tid };

		if (!(delba & BIT(tid)))
			continue;
		ether_addr_copy(body + 2, s->peer);
		body[8] = 1;
		ret = command(s, 68, body, sizeof(body));
		if (ret)
			return ret;
		dev_info(&s->control->pdev->dev,
			 "BA session tid %u: no progress in %u reorder timeouts, DELBA sent\n",
			 tid, WCN_RO_MAX_TIMEOUTS);
	}
	return 0;
}
/* main.c sprdwl_inetaddr_event NETDEV_UP: an IPv4 address on wlan0
 * marks the AP's entry ip_acquired, as a DHCP REQUEST or ACK sent does.
 */
static void txba_note_address(struct station *s)
{
	struct in_device *in;
	bool have;

	if (s->txba.ip || !s->connected)
		return;
	rcu_read_lock();
	in = __in_dev_get_rcu(s->wdev.netdev);
	have = in && rcu_dereference(in->ifa_list);
	rcu_read_unlock();
	if (!have)
		return;
	spin_lock_bh(&s->dp_lock);
	s->txba.ip = true;
	spin_unlock_bh(&s->dp_lock);
}
/* Daily TX block ack (tx-ba.h; cdba942 sprdwl_tx_addba, the
 * SPRDWL_WORK_ADDBA work and sprdwl_tx_ba_mgmt): one ADDBA_REQ
 * (command 40) per TID that NAPI marked, for the AP's entry. A reply
 * result other than 0 (ADDBA_REQ_RESULT_SUCCESS) frees the TID for a
 * request 3 s after the last; a refused command does not (the vendor
 * keeps ba_tx_done_map then). Never a station failure but a timeout.
 */
static int tx_addba(struct station *s)
{
	u8 lut, peer[ETH_ALEN];
	unsigned int tid;
	u16 want;
	int ret;

	txba_note_address(s);
	spin_lock_bh(&s->dp_lock);
	want = s->txba.want;
	s->txba.want = 0;
	lut = s->lut;
	ether_addr_copy(peer, s->peer);
	spin_unlock_bh(&s->dp_lock);
	if (!want)
		return 0;
	if (s->control->api[WCN_CMD_ADDBA_REQ] != 1 || !s->connected || !lut) {
		if (s->addba_logged++ < 8)
			dev_info(&s->control->pdev->dev,
				 "TX BA: no ADDBA_REQ for TIDs %#x: firmware API 40=%u, connected %d, LUT %u\n",
				 want, s->control->api[WCN_CMD_ADDBA_REQ],
				 s->connected, lut);
		return 0;
	}
	for (tid = 0; tid < WCN_TXBA_TIDS; tid++) {
		u8 body[WCN_ADDBA_BODY], reply[1 + WCN_ADDBA_BODY] = {};
		size_t got = 0;
		u32 state;
		bool ok;

		if (!(want & BIT(tid)))
			continue;
		wcn_addba_body(body, lut, peer, tid);
		ret = command_ctx(s, CTX(s), WCN_CMD_ADDBA_REQ, body,
				  sizeof(body), &got, &state, reply,
				  sizeof(reply));
		if (ret && ret != -EREMOTEIO)
			return ret;
		/* sprdwl_tx_ba_mgmt: rbuf starts zeroed, so a reply with no
		 * body is success.
		 */
		ok = !ret && reply[0] == 0;
		s->addba_sent++;
		if (ok)
			s->addba_ok++;
		else
			s->addba_failed++;
		if (!ret) {
			spin_lock_bh(&s->dp_lock);
			if (s->lut == lut)
				wcn_txba_result(&s->txba, tid, ok);
			spin_unlock_bh(&s->dp_lock);
		}
		if (s->addba_logged++ < 8)
			dev_info(&s->control->pdev->dev,
				 "TX BA tid %u: ADDBA_REQ %s (%s, result %u, %zu reply bytes)\n",
				 tid, ok ? "accepted" : "failed",
				 ret ? "command refused" : "replied", reply[0],
				 got);
	}
	return 0;
}
/* Port 1 without waiting, up to MAX messages, each handled; the number
 * handled, or the station failure.
 */
static int port1_drain(struct station *s, unsigned int max)
{
	unsigned int i;
	int n, ret;

	for (i = 0; i < max; i++) {
		n = wcn_reap(HIF(s), 1, false);
		if (n == -EAGAIN)
			break;
		if (n < 0)
			return fullmac_fail(s, n, "port 1 (channel 7)");
		fullmac_count_port(s, 0, wcn_buf(HIF(s), 1), n);
		ret = port1_message(s, wcn_buf(HIF(s), 1), n);
		if (ret)
			return fullmac_fail(s, ret, "port 1 (channel 7)");
		wcn_post(HIF(s), 1, 0);
	}
	return i;
}
/* Daily worker (process context, station lock): port 1, events the data
 * ports deferred, BA commands, command-path frames, the scan timer and
 * a scan abort after a TX watchdog timeout (main.c sprdwl_tx_timeout).
 * It runs at once after a port-1 IRQ or queued work, else every 10 ms,
 * and then kicks NAPI, which bounds what a lost data-port MSI costs.
 */
static void daily_poll(struct work_struct *work)
{
	struct station *s =
		container_of(to_delayed_work(work), struct station, poll);
	struct sk_buff *skb;
	int i, ret;

	mutex_lock(&s->lock);
	if (s->stopping || s->error)
		goto out;
	if (port1_drain(s, 32) < 0)
		goto out;
	while ((skb = skb_dequeue(&s->dp_events))) {
		ret = event(s, skb->data, skb->len);
		kfree_skb(skb);
		if (ret) {
			fullmac_fail(s, ret, "event from a data port");
			goto out;
		}
	}
	if (ba_commands(s) || tx_addba(s))
		goto out;
	for (i = 0; i < 16 && (skb = skb_dequeue(&s->cmd_queue)); i++) {
		ret = send_cmd_frame(s, skb);
		dev_kfree_skb(skb);
		if (ret) {
			fullmac_fail(s, ret, "TX_DATA frame");
			goto out;
		}
	}
	if (READ_ONCE(s->tx_timeout_seen)) {
		WRITE_ONCE(s->tx_timeout_seen, false);
		if (s->scan_req) {
			dev_info(&s->control->pdev->dev,
				 "scan %u aborted: TX queue stopped for 2 s\n",
				 s->scans);
			scan_finish(s, true, -3);
		}
	}
	if (s->scan_req && time_after(jiffies, s->scan_deadline)) {
		dev_info(&s->control->pdev->dev, "scan %u timeout\n", s->scans);
		scan_finish(s, true, -1);
	}
	schedule_delayed_work(&s->poll, skb_queue_len(&s->cmd_queue) ? 0 :
			      msecs_to_jiffies(10));
	if (s->napi_on) {
		WRITE_ONCE(s->kicked, true);
		local_bh_disable();
		napi_schedule(&s->napi);
		local_bh_enable();
	}
out:
	mutex_unlock(&s->lock);
}
static netdev_tx_t xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct station *s = wiphy_priv(dev->ieee80211_ptr->wiphy);

	if (wcn_daily)
		return datapath_xmit(skb, dev);
	if (skb_queue_len(&s->queue) >= 32) {
		dev_kfree_skb_any(skb);
		dev->stats.tx_dropped++;
	} else
		skb_queue_tail(&s->queue, skb);
	return NETDEV_TX_OK;
}
static void tx_timeout(struct net_device *dev, unsigned int txqueue)
{
	if (wcn_daily)
		datapath_tx_timeout(dev, txqueue);
}
const struct net_device_ops fullmac_netops = { .ndo_start_xmit = xmit,
					       .ndo_tx_timeout = tx_timeout };
#include "fullmac-connect.inc"

void fullmac_init(struct station *s)
{
	static const u32 ciphers[] = { WLAN_CIPHER_SUITE_CCMP };
	struct wiphy *w = s->wdev.wiphy;
	w->cipher_suites = ciphers;
	w->n_cipher_suites = 1;
	w->max_scan_ie_len = 255;
	skb_queue_head_init(&s->queue);
	skb_queue_head_init(&s->cmd_queue);
	skb_queue_head_init(&s->dp_events);
	__skb_queue_head_init(&s->rx_out);
	spin_lock_init(&s->dp_lock);
	mutex_init(&s->lock);
	INIT_DELAYED_WORK(&s->poll, wcn_daily ? daily_poll : poll);
}
/* Daily: the worker owns the command RX port from now on, so scans,
 * connects and key commands all use command() (events interleave).
 */
static void port1_notify(void *arg)
{
	struct station *s = arg;

	mod_delayed_work(system_percpu_wq, &s->poll, 0);
}
void fullmac_daily_start(struct station *s)
{
	mutex_lock(&s->lock);
	wcn_post(HIF(s), 1, 0);
	s->active = true;
	mutex_unlock(&s->lock);
	datapath_start(s);
	wcn_port_notify(HIF(s), 1, port1_notify, s);
	schedule_delayed_work(&s->poll, 0);
}
void fullmac_release(struct station *s)
{
	if (!wcn_daily)
		return;
	wcn_port_notify(HIF(s), 1, NULL, NULL);
	datapath_close(s);
	cancel_delayed_work_sync(&s->poll);
}

#include "fullmac-stop.inc"
