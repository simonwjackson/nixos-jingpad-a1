/* SPDX-License-Identifier: GPL-2.0-only */
/* Daily station table and TX block-ack rules without kernel state, shared
 * by fullmac.c, datapath.c and the offline test tests/check-push.c.
 *
 * Event 245 (WIFI_EVENT_STA_LUT_INDEX), cdba942 cmdevt.h
 * sprdwl_sta_lut_ind and if_sc2355.c sprdwl_event_sta_lut: the firmware
 * adds, updates or deletes one entry of its station table (LUT 0-31;
 * 0-5 are the firmware's own, sprdwl_dis_flush_txlist refuses them). The
 * vendor ignores a body shorter than 11 bytes and any action it does not
 * know; it acts on every index and context.
 *
 * TX block ack, cdba942 tx_msg_sc2355.c prepare_addba and if_sc2355.c
 * sprdwl_tx_addba: after more than 9 data frames to a peer that has an
 * IP address (DHCP REQUEST or ACK sent, or an address on the interface)
 * and HT, the host asks the firmware for a TX BA session of the frame's
 * TID (WIFI_CMD_ADDBA_REQ, command 40, window 64), once per TID; a TID
 * whose request failed is asked again 3 s after the last request.
 * The frame's TID is qos.c pkt_get_prio of the IP TOS or traffic class.
 */
#ifndef JP_TX_BA_H
#define JP_TX_BA_H
#include <linux/errno.h>

#define WCN_LUT_DEL 0			/* if_sc2355.h DEL_LUT_INDEX */
#define WCN_LUT_ADD 1			/* ADD_LUT_INDEX */
#define WCN_LUT_UPD 2			/* UPD_LUT_INDEX */
#define WCN_LUT_MAX 32			/* MAX_LUT_NUM */
#define WCN_LUT_FIRST_PEER 6		/* below: the firmware's own */
#define WCN_LUT_BODY 11			/* sizeof(struct sprdwl_sta_lut_ind) */

#define WCN_CMD_ADDBA_REQ 40		/* cmdevt.h WIFI_CMD_ADDBA_REQ */
#define WCN_ADDBA_BODY 12		/* sizeof(struct host_addba_param) */
#define WCN_ADDBA_WIN 64		/* sprdwl_tx_addba WIN_SIZE */
#define WCN_ADDBA_RETRY_MS 3000		/* prepare_addba "delay 3s" */
#define WCN_TXBA_TIDS 8

struct wcn_lut_event {
	unsigned char ctx, action, index, ra[6], ht, vht;
};

/* What event 245 does to this station's peer entry. */
enum wcn_lut_effect {
	WCN_LUT_IGNORE,		/* another context, a firmware entry, unknown */
	WCN_LUT_SET,		/* ADD: the AP's entry is INDEX now */
	WCN_LUT_RESET,		/* UPD: sessions end (peer_entry_delba), then SET */
	WCN_LUT_CLEAR,		/* DEL of the current entry */
};

/* -EPROTO only when the body is too short; the vendor then ignores it. */
static inline int wcn_lut_parse(const unsigned char *p, unsigned int n,
				struct wcn_lut_event *ev)
{
	if (n < WCN_LUT_BODY)
		return -EPROTO;
	ev->ctx = p[0];
	ev->action = p[1];
	ev->index = p[2];
	__builtin_memcpy(ev->ra, p + 3, 6);
	ev->ht = p[9];
	ev->vht = p[10];
	return 0;
}

/* CTX is this station's context, LUT its current entry (0: none). An
 * entry of another context is that context's (the vendor keeps a table
 * of all; this station keeps only its own); an entry below 6 cannot
 * carry this station's unicast data (sprdwl_intf_fill_msdu_dscr "sta
 * disconn, no data tx").
 */
static inline enum wcn_lut_effect
wcn_lut_effect(const struct wcn_lut_event *ev, unsigned char ctx,
	       unsigned char lut)
{
	if (ev->ctx != ctx || ev->index >= WCN_LUT_MAX)
		return WCN_LUT_IGNORE;
	switch (ev->action) {
	case WCN_LUT_DEL:
		return lut && ev->index == lut ? WCN_LUT_CLEAR : WCN_LUT_IGNORE;
	case WCN_LUT_ADD:
	case WCN_LUT_UPD:
		if (ev->index < WCN_LUT_FIRST_PEER)
			return WCN_LUT_IGNORE;
		return ev->action == WCN_LUT_UPD ? WCN_LUT_RESET : WCN_LUT_SET;
	default:
		return WCN_LUT_IGNORE;
	}
}

/* qos.c pkt_get_prio on an Ethernet frame of LEN bytes: the 802.1Q
 * priority, else the top three bits of the IPv4 TOS or IPv6 traffic
 * class (0 for anything else): 0/3 BE (0), 1/2 BK (1), 4/5 VI (4),
 * 6/7 VO (6).
 */
static inline unsigned char wcn_tx_tid(const unsigned char *eth,
				       unsigned int len)
{
	const unsigned char *ip = eth + 14;
	unsigned char tos;

	if (len < 16)
		return 0;
	if (eth[12] == 0x81 && eth[13] == 0x00)
		return eth[14] >> 5;
	if (ip[0] >> 4 == 4)
		tos = ip[1];
	else if (ip[0] >> 4 == 6)
		tos = (ip[0] & 15) << 4 | ip[1] >> 4;
	else
		tos = 0;
	switch (tos & 0xe0) {
	case 0x00:
	case 0x60:
		return 0;
	case 0x20:
	case 0x40:
		return 1;
	case 0x80:
	case 0xa0:
		return 4;
	default:
		return 6;
	}
}

/* One peer's TX BA state (sprdwl_peer_entry tx_num, ba_tx_done_map,
 * time[], ip_acquired, ht_enable); WANT: TIDs whose request the worker
 * still has to send. Zero it for a new peer entry.
 */
struct wcn_txba {
	unsigned int tx_num;
	unsigned short done, asked, want;
	unsigned long asked_at[WCN_TXBA_TIDS];
	_Bool ip, ht;
};

/* One data frame of TID to the peer at time NOW (RETRY: 3 s in the
 * caller's ticks): 1 when it starts a request for TID.
 */
static inline int wcn_txba_frame(struct wcn_txba *b, unsigned int tid,
				 unsigned long now, unsigned long retry)
{
	b->tx_num++;
	if (tid >= WCN_TXBA_TIDS || b->tx_num <= 9 || !b->ip || !b->ht ||
	    (b->done & 1u << tid))
		return 0;
	if ((b->asked & 1u << tid) && (long)(now - b->asked_at[tid]) <= (long)retry)
		return 0;
	b->asked |= 1u << tid;
	b->asked_at[tid] = now;
	b->done |= 1u << tid;
	b->want |= 1u << tid;
	return 1;
}

/* The firmware's answer to the request of TID (sprdwl_tx_ba_mgmt), or a
 * DELTXBA event (reorder.c SPRDWL_DELTXBA_EVENT, OK false): a TID that
 * has no session may be asked again, 3 s after its last request.
 */
static inline void wcn_txba_result(struct wcn_txba *b, unsigned int tid,
				   _Bool ok)
{
	if (tid < WCN_TXBA_TIDS && !ok)
		b->done &= ~(1u << tid);
}

/* struct host_addba_param for TID to the peer at LUT with address RA:
 * dialog token 1, A-MSDU not permitted, immediate policy, window 64,
 * no timeout. The parameter set is a little-endian bit field: A-MSDU
 * bit 0, policy bit 1, TID bits 2-5, buffer size bits 6-15.
 */
static inline void wcn_addba_body(unsigned char *b, unsigned char lut,
				  const unsigned char *ra, unsigned int tid)
{
	unsigned int param = 1u << 1 | (tid & 15) << 2 | WCN_ADDBA_WIN << 6;

	b[0] = lut;
	__builtin_memcpy(b + 1, ra, 6);
	b[7] = 1;
	b[8] = param & 0xff;
	b[9] = param >> 8;
	b[10] = b[11] = 0;
}
#endif
