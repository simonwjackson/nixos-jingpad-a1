/* SPDX-License-Identifier: GPL-2.0-only */
/* Station decisions without kernel state, shared by fullmac.c and the
 * offline test tests/check-station.c.
 */
#ifndef JP_STATION_RX_H
#define JP_STATION_RX_H
#include <linux/types.h>
#include <linux/errno.h>

/* Receive replay check of one key/TID. cdba942 reorder.c: after
 * reset_pn (an ADD for a key slot that had a key), the first frame at or
 * below the old PN starts the new key's sequence; until then frames
 * above the old PN pass as usual. Without RESET: strictly increasing.
 */
static inline int wcn_rx_pn_accept(__u64 *last, _Bool *reset, __u64 pn)
{
	if (*reset && pn <= *last)
		*reset = 0;
	else if (pn <= *last)
		return 0;
	*last = pn;
	return 1;
}

/* How far SEQ (a 12-bit seq_num) lies behind LAST: 0 the same, 1..2047
 * older, 2048..4095 newer (IEEE 802.11 modulo-4096 comparison).
 */
static inline unsigned int wcn_seq_behind(unsigned short last,
					  unsigned short seq)
{
	return (unsigned int)(last - seq) & 0xfff;
}

/* A frame wcn_rx_pn_accept refused (PN <= LAST_PN), by kind:
 *   WCN_PN_SAME   the PN of the last accepted MPDU: that MPDU again (a
 *                 retransmission the MAC passed up, or a subframe after
 *                 its MPDU ended)
 *   WCN_PN_OLDER  a lower PN on an older seq_num: an earlier MPDU that
 *                 arrived after a later one (reordered, e.g. an A-MPDU
 *                 retransmission; cdba942 reorder.c would have put it in
 *                 order inside a BA session)
 *   WCN_PN_OTHER  a lower PN on the same or a newer seq_num: neither
 */
#define WCN_PN_SAME 0
#define WCN_PN_OLDER 1
#define WCN_PN_OTHER 2
static inline int wcn_rx_pn_drop_kind(__u64 last_pn, __u64 pn,
				      unsigned short last_seq,
				      unsigned short seq)
{
	unsigned int behind = wcn_seq_behind(last_seq, seq);

	if (pn == last_pn)
		return WCN_PN_SAME;
	return behind >= 1 && behind < 2048 ? WCN_PN_OLDER : WCN_PN_OTHER;
}
static inline const char *wcn_rx_pn_drop_name(int kind)
{
	return kind == WCN_PN_SAME ? "same PN" :
	       kind == WCN_PN_OLDER ? "older seq" : "lower PN, seq not older";
}

/* The RX descriptor (cdba942 rx_msg_sc2355.h struct rx_msdu_desc, words
 * 7 to 13, 28 bytes, little-endian bit fields, first field in bit 0)
 * reduced to the fields the station reads. In an MH buffer it follows
 * the 28-byte rx_mh_desc; inline (type 3) frames start with it.
 *   byte 0       host_type:4, ctx_id:4
 *   byte 1       msdu_offset: the 802.3 header from the start of the
 *                buffer (the vendor subtracts the rx_mh_desc)
 *   bytes 2-3    msdu_len: the 802.3 frame
 *   byte 8       base address bits 32-39, or short_pkt_num (inline)
 *   byte 9       msdu_index_of_mpdu
 *   bytes 10-11  bit 4 first_msdu_of_mpdu, bit 5 last_msdu_of_mpdu
 *   word 10 (12) bit 4 bc_mc_flag, 8 snap_hdr_present, 11 ampdu_flag,
 *                12 amsdu_flag, 13 qos_flag, bits 16-19 tid, 20-31 seq_num
 *   word 11 (16) pn_l
 *   word 12 (20) bits 0-15 pn_h, 16-19 frag_num, 20 more_frag_bit,
 *                24-27 cipher_type, 31 data_write_done
 * The vendor PCIe path (mm.c mm_buffer_unlink) hands each returned MH
 * buffer to sprdwl_rx_process as one MSDU: the MAC puts each A-MSDU
 * subframe in its own buffer as an 802.3 frame (LLC/SNAP removed:
 * snap_hdr_present; no padding), so the host neither splits subframes
 * nor strips LLC/SNAP or padding. No vendor code reads amsdu_flag.
 * Fragments do reach the host: defrag.c reassembles them.
 */
#define WCN_RXD_SIZE 28
struct wcn_rxd {
	unsigned int ctx, offset, len, index, tid, seq, frag, cipher;
	_Bool first_msdu, last_msdu, snap, ampdu, amsdu, more_frag, done, qos,
		bcmc;
	__u64 pn;
};
static inline unsigned int wcn_le32(const unsigned char *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (unsigned int)p[3] << 24;
}

/* The first byte of a command reply or an event (cdba942 msg.h struct
 * sprdwl_common_hdr): type:3, reserv:1, rsp:1, ctx_id:3. The vendor
 * dispatches on the three type bits only (rx_msg_sc2355.c
 * sprdwl_rx_process). Bit 3 is the resume bit (SPRD_HEAD_GET_RESUME_BIT;
 * tracer.c trace_rx_wakeup: the commands or events between
 * WIFI_CMD_POWER_SAVE and its response). a run on the tablet: the POWER_SAVE reply
 * came with first byte 0x08, and an event during its wait was refused by
 * a check of four bits ("event header").
 */
#define WCN_HDR_TYPE(b) ((b) & 7)
#define WCN_HDR_RESUME 0x08
#define WCN_HDR_CMD 0
#define WCN_HDR_EVENT 1
/* A reply or an event as framed in N received bytes: header type TYPE,
 * at least the 12-byte header, plen (LE16 at 2, header included) from 12
 * to N. 0 or -EPROTO.
 */
static inline int wcn_hdr_framed(const unsigned char *p, unsigned int n,
				 unsigned int type)
{
	unsigned int plen;

	if (n < 12 || WCN_HDR_TYPE(p[0]) != type)
		return -EPROTO;
	plen = p[2] | p[3] << 8;
	return plen >= 12 && plen <= n ? 0 : -EPROTO;
}
/* The exchange path's wait (commands.c wcn_cmd) for the reply to
 * command ID with STAMP: 1 when the message P of N bytes is something
 * else and is dropped. Not daily: only the coex BT event COEX. Daily, as
 * cdba942 cmdevt.c (events apart from replies; sprdwl_rx_rsp_process
 * drops a "mismatched rsp"): any event, and any reply of another command
 * or stamp, resume bit or not.
 */
static inline int wcn_cmd_stale(const unsigned char *p, unsigned int n,
				unsigned char id, unsigned int stamp,
				unsigned char coex, _Bool daily)
{
	if (n >= 12 && WCN_HDR_TYPE(p[0]) == WCN_HDR_EVENT)
		return daily || (n >= 13 && p[1] == coex);
	return daily && n >= 12 && WCN_HDR_TYPE(p[0]) == WCN_HDR_CMD &&
	       (p[1] != id || wcn_le32(p + 4) != stamp);
}
/* The station's command wait (fullmac.c command_ctx): what one message
 * on the command port is. An event goes to the event handler, which
 * checks its framing; another type (data on port 1) to the data path.
 * A reply must be framed within MAX bytes; it answers the wait when its
 * context, command and stamp are the command's.
 */
enum wcn_wait {
	WCN_WAIT_REPLY,
	WCN_WAIT_EVENT,
	WCN_WAIT_OTHER,
	WCN_WAIT_MISMATCH,
	WCN_WAIT_BAD,
};
static inline enum wcn_wait wcn_wait_class(const unsigned char *p,
					   unsigned int n, unsigned int max,
					   unsigned char ctx, unsigned char id,
					   unsigned int stamp)
{
	if (!n)
		return WCN_WAIT_BAD;
	if (WCN_HDR_TYPE(p[0]) == WCN_HDR_EVENT)
		return WCN_WAIT_EVENT;
	if (WCN_HDR_TYPE(p[0]) != WCN_HDR_CMD)
		return WCN_WAIT_OTHER;
	if (n > max || wcn_hdr_framed(p, n, WCN_HDR_CMD))
		return WCN_WAIT_BAD;
	if (p[0] >> 5 != ctx || p[1] != id || wcn_le32(p + 4) != stamp)
		return WCN_WAIT_MISMATCH;
	return WCN_WAIT_REPLY;
}
static inline void wcn_rxd_decode(const unsigned char *d, struct wcn_rxd *r)
{
	unsigned int bits = d[10] | d[11] << 8, w10 = wcn_le32(d + 12),
		     w12 = wcn_le32(d + 20);

	r->ctx = d[0] >> 4;
	r->offset = d[1];
	r->len = d[2] | d[3] << 8;
	r->index = d[9];
	r->first_msdu = bits >> 4 & 1;
	r->last_msdu = bits >> 5 & 1;
	r->bcmc = w10 >> 4 & 1;
	r->snap = w10 >> 8 & 1;
	r->ampdu = w10 >> 11 & 1;
	r->amsdu = w10 >> 12 & 1;
	r->qos = w10 >> 13 & 1;
	r->tid = w10 >> 16 & 15;
	r->seq = w10 >> 20;
	r->pn = (__u64)(w12 & 0xffff) << 32 | wcn_le32(d + 16);
	r->frag = w12 >> 16 & 15;
	r->more_frag = w12 >> 20 & 1;
	r->cipher = w12 >> 24 & 15;
	r->done = w12 >> 31;
}

/* The bounds deliver() needs before it reads the 802.3 frame of a SIZE
 * byte buffer (MH: rx_mh_desc and this descriptor before the frame):
 * the frame lies inside the buffer after both descriptors and holds an
 * Ethernet header, or the two addresses for a later fragment.
 */
static inline int wcn_rxd_bounds(const struct wcn_rxd *r, unsigned int size,
				 _Bool mh)
{
	unsigned int head = mh ? 2 * WCN_RXD_SIZE : WCN_RXD_SIZE;

	if (r->offset < head || r->offset > size || r->len > size - r->offset ||
	    r->len < (r->frag ? 12u : 14u))
		return -EPROTO;
	return 0;
}

/* The MPDU whose A-MSDU subframes are still arriving, per key/TID. */
struct wcn_amsdu {
	_Bool open;
	unsigned short seq;
	__u64 pn;
};
/* Replay check of one MSDU. cdba942 reorder.c checks the PN once per
 * MPDU (replay_detection on the MPDU's first MSDU); the further MSDUs of
 * an A-MSDU join that MPDU when they carry the same seq_num and PN and
 * the MPDU has not ended (insert_msdu: is_same_pn, last_msdu_of_mpdu).
 * So a subframe of the open MPDU with the same seq_num and PN passes
 * without a new PN (2); every other frame closes the open MPDU and needs
 * a strictly higher PN (wcn_rx_pn_accept: 1, or 0 for a replay); an
 * A-MSDU subframe that is not the last one opens it.
 */
static inline int wcn_rx_msdu_accept(__u64 *last, _Bool *reset,
				     struct wcn_amsdu *a,
				     const struct wcn_rxd *r)
{
	if (r->amsdu && a->open && a->seq == r->seq && a->pn == r->pn) {
		a->open = !r->last_msdu;
		return 2;
	}
	a->open = 0;
	if (!wcn_rx_pn_accept(last, reset, r->pn))
		return 0;
	if (r->amsdu && !r->last_msdu) {
		a->open = 1;
		a->seq = r->seq;
		a->pn = r->pn;
	}
	return 1;
}

/* Fragment reassembly, cdba942 defrag.c: MAX_DEFRAG_NUM (3) nodes; the
 * first fragment (frag_num 0, more_frag_bit) takes the node of its
 * key/TID, else a free one, else the oldest; a later fragment joins only
 * with the node's seq_num and frag_num + 1; the one without
 * more_frag_bit completes it. The first fragment's 802.3 frame is kept
 * whole; a later one adds its bytes after its own header: ETH_HLEN with
 * snap_hdr_present, else the two addresses (2 * ETH_ALEN). Beyond the
 * vendor: every fragment passes the replay check, a later one needs
 * PN = previous + 1 (IEEE 802.11 CCMP, as mac80211), so fragments of two
 * MPDUs cannot be mixed, and the frame is at most 14 + 2304 bytes.
 */
#define WCN_DEFRAG_NODES 3
#define WCN_DEFRAG_MAX (14 + 2304)
#define WCN_FRAG_HELD 0
#define WCN_FRAG_DONE 1
#define WCN_FRAG_REPLAY (-1)
#define WCN_FRAG_DROP (-2)
struct wcn_defrag {
	_Bool used;
	unsigned char group, tid, frag;
	unsigned short seq;
	__u64 pn;
	unsigned int len, age;
	unsigned char buf[WCN_DEFRAG_MAX];
};
/* ETH: the fragment's 802.3 frame of R->len bytes. On WCN_FRAG_DONE,
 * *DONE is the node with the whole frame (buf, len), free again.
 */
static inline int wcn_defrag_add(struct wcn_defrag *nodes, unsigned int *clock,
				 int group, const struct wcn_rxd *r,
				 const unsigned char *eth, __u64 *last,
				 _Bool *reset, struct wcn_defrag **done)
{
	struct wcn_defrag *n = 0;
	unsigned int hdr = r->snap ? 14 : 12, i;

	for (i = 0; i < WCN_DEFRAG_NODES; i++)
		if (nodes[i].used && nodes[i].group == group &&
		    nodes[i].tid == r->tid)
			n = &nodes[i];
	if (!r->frag) {
		if (!r->more_frag || r->len < 14 || r->len > WCN_DEFRAG_MAX)
			return WCN_FRAG_DROP;
		if (!wcn_rx_pn_accept(last, reset, r->pn))
			return WCN_FRAG_REPLAY;
		for (i = 0; !n && i < WCN_DEFRAG_NODES; i++)
			if (!nodes[i].used)
				n = &nodes[i];
		if (!n) {
			n = nodes;
			for (i = 1; i < WCN_DEFRAG_NODES; i++)
				if (nodes[i].age < n->age)
					n = &nodes[i];
		}
		n->used = 1;
		n->group = group;
		n->tid = r->tid;
		n->seq = r->seq;
		n->frag = 0;
		n->pn = r->pn;
		n->age = ++*clock;
		n->len = r->len;
		__builtin_memcpy(n->buf, eth, r->len);
		return WCN_FRAG_HELD;
	}
	if (!n || n->seq != r->seq || n->frag + 1u != r->frag ||
	    n->pn + 1 != r->pn || r->len < hdr ||
	    r->len - hdr > WCN_DEFRAG_MAX - n->len)
		return WCN_FRAG_DROP;
	if (!wcn_rx_pn_accept(last, reset, r->pn))
		return WCN_FRAG_REPLAY;
	__builtin_memcpy(n->buf + n->len, eth + hdr, r->len - hdr);
	n->len += r->len - hdr;
	n->frag = r->frag;
	n->pn = r->pn;
	if (r->more_frag)
		return WCN_FRAG_HELD;
	n->used = 0;
	*done = n;
	return WCN_FRAG_DONE;
}

/* Event 243 (WIFI_EVENT_BA) body, cdba942 cmdevt.h sprdwl_event_ba:
 * type, tid, LUT, reserved, then LE16 win_start and win_size
 * (win_param) or LE16 seq_num (msdu_param). -EPROTO if malformed.
 */
#define WCN_BA_ADDBA_REQ 0
#define WCN_BA_DELBA 2
#define WCN_BA_BAR 3
#define WCN_BA_FILTER 4
#define WCN_BA_DELTXBA 6
struct wcn_ba_event {
	unsigned char type, tid, lut;
	unsigned short win_start, win_size;
};
static inline int wcn_ba_parse(const unsigned char *p, unsigned int n,
			       struct wcn_ba_event *ev)
{
	if (n != 8 || p[1] > 15)
		return -EPROTO;
	ev->type = p[0];
	ev->tid = p[1];
	ev->lut = p[2];
	ev->win_start = p[4] | p[5] << 8;
	ev->win_size = p[6] | p[7] << 8;
	return 0;
}

/* Block-ack reorder buffer of one TID, cdba942 reorder.c, without its
 * locks and timers: the caller holds its lock, passes the time (NOW, in
 * the caller's ticks) and calls wcn_ro_timeout from its poll. MSDUs are
 * the caller's (opaque pointers); OPS links an MSDU after the tail of an
 * MPDU (link), hands one whole MPDU of RO on in sequence order (out;
 * HEAD is NULL for a filter event's placeholder) and frees an MSDU chain
 * (drop).
 * The PN replay check is the caller's, in out, after reordering
 * (reorder.c send_reorder_skb, replay_detection).
 */
#define WCN_RO_TIDS 8		/* reorder.h NUM_TIDS */
#define WCN_RO_SLOTS 128	/* get_index_size(2 * 64), the largest here */
#define WCN_RO_MAX_TIMEOUTS 60	/* reorder.h MAX_TIMEOUT_CNT */
#define WCN_SEQ_MASK 0xfff
static inline unsigned short wcn_seq_add(unsigned short a, unsigned short b)
{
	return (a + b) & WCN_SEQ_MASK;
}
static inline unsigned short wcn_seq_sub(unsigned short a, unsigned short b)
{
	return (a - b) & WCN_SEQ_MASK;
}
/* rx_msg_sc2355.h seqno_leq: A at or before B, modulo 4096. */
static inline _Bool wcn_seq_leq(unsigned short a, unsigned short b)
{
	return (a <= b && b - a < 2048) || (a > b && a - b >= 2048);
}
struct wcn_ro_pkt {
	void *head, *tail;
	__u64 pn;
	unsigned short seq, msdu_num;
	_Bool last;
};
struct wcn_ro {
	_Bool active, armed;
	unsigned short win_start, win_limit, win_tail, win_size, buff_cnt;
	unsigned int mask, timeouts;
	unsigned long deadline, period;
	struct wcn_ro_pkt pkt[WCN_RO_SLOTS];
};
struct wcn_ro_ops {
	void (*link)(void *tail, void *msdu);
	void (*out)(void *ctx, struct wcn_ro *ro, struct wcn_ro_pkt *p);
	void (*drop)(void *ctx, void *head);
	void *ctx;
};
static inline void wcn_ro_send(struct wcn_ro *ro, const struct wcn_ro_ops *ops,
			       struct wcn_ro_pkt *p)
{
	ops->out(ops->ctx, ro, p);
	__builtin_memset(p, 0, sizeof(*p));
}
/* reorder.c mod_reorder_timer. */
static inline void wcn_ro_mod_timer(struct wcn_ro *ro, unsigned long now)
{
	if (ro->buff_cnt) {
		ro->armed = 1;
		ro->deadline = now + ro->period;
	} else {
		ro->armed = 0;
		ro->timeouts = 0;
	}
}
/* send_msdu_in_order: complete MPDUs from win_start; the new start. */
static inline unsigned short wcn_ro_in_order(struct wcn_ro *ro,
					     const struct wcn_ro_ops *ops)
{
	unsigned short seq = ro->win_start;

	for (;;) {
		struct wcn_ro_pkt *p = &ro->pkt[seq & ro->mask];

		if (!ro->buff_cnt || !p->last)
			break;
		wcn_ro_send(ro, ops, p);
		ro->buff_cnt--;
		seq++;
	}
	return seq & WCN_SEQ_MASK;
}
/* send_msdu_with_gap: whatever is held from win_start up to LAST. */
static inline void wcn_ro_with_gap(struct wcn_ro *ro,
				   const struct wcn_ro_ops *ops,
				   unsigned short last)
{
	unsigned short seq = ro->win_start, num = wcn_seq_sub(last, seq);

	while (num--) {
		struct wcn_ro_pkt *p = &ro->pkt[seq & ro->mask];

		if (ro->buff_cnt && p->msdu_num) {
			wcn_ro_send(ro, ops, p);
			ro->buff_cnt--;
		}
		seq++;
	}
}
/* The window from START on: what is then in order goes out. */
static inline void wcn_ro_advance(struct wcn_ro *ro,
				  const struct wcn_ro_ops *ops,
				  unsigned short start)
{
	ro->win_start = start;
	ro->win_start = wcn_ro_in_order(ro, ops);
	ro->win_limit = wcn_seq_add(ro->win_start, ro->win_size - 1);
}
/* flush_reorder_buffer: free every held MSDU. */
static inline void wcn_ro_flush(struct wcn_ro *ro, const struct wcn_ro_ops *ops)
{
	unsigned int i;

	for (i = 0; i <= ro->mask && i < WCN_RO_SLOTS; i++) {
		if (ro->pkt[i].head)
			ops->drop(ops->ctx, ro->pkt[i].head);
		__builtin_memset(&ro->pkt[i], 0, sizeof(ro->pkt[i]));
	}
	ro->buff_cnt = 0;
}
/* wlan_addba_event: a session from WIN_START over WIN_SIZE MPDUs, held in
 * a power of two of at least 2 * WIN_SIZE slots (at least 64). -EINVAL
 * when one is active already (the vendor answers that ADDBA with success
 * 0) or the window needs more than WCN_RO_SLOTS.
 */
static inline int wcn_ro_start(struct wcn_ro *ro, unsigned short win_start,
			       unsigned short win_size, unsigned long period)
{
	unsigned int size = 64;

	if (ro->active || !win_size)
		return -EINVAL;
	while (size < 2u * win_size)
		size <<= 1;
	if (size > WCN_RO_SLOTS)
		return -EINVAL;
	__builtin_memset(ro, 0, sizeof(*ro));
	ro->win_size = win_size;
	ro->win_start = win_start & WCN_SEQ_MASK;
	ro->win_limit = wcn_seq_add(ro->win_start, win_size - 1);
	ro->win_tail = wcn_seq_sub(ro->win_start, 1);
	ro->mask = size - 1;
	ro->period = period;
	ro->active = 1;
	return 0;
}
/* wlan_delba_event: what is in order goes out, the rest is freed. */
static inline void wcn_ro_stop(struct wcn_ro *ro, const struct wcn_ro_ops *ops)
{
	if (ro->active) {
		ro->win_start = wcn_ro_in_order(ro, ops);
		wcn_ro_flush(ro, ops);
	}
	ro->active = ro->armed = 0;
	ro->timeouts = 0;
}
/* insert_msdu: 0, or -EINVAL when the slot holds another MPDU (an
 * A-MSDU subframe joins only its own unfinished MPDU at the same PN).
 */
static inline int wcn_ro_put(struct wcn_ro *ro, const struct wcn_ro_ops *ops,
			     unsigned short seq, __u64 pn, _Bool last,
			     void *msdu)
{
	struct wcn_ro_pkt *p = &ro->pkt[seq & ro->mask];

	if (p->msdu_num) {
		if (p->seq != seq || p->last || p->pn != pn)
			return -EINVAL;
		if (msdu) {
			if (p->tail)
				ops->link(p->tail, msdu);
			else
				p->head = msdu;
			p->tail = msdu;
		}
		p->msdu_num++;
		p->last = last;
		return 0;
	}
	p->head = p->tail = msdu;
	p->seq = seq;
	p->pn = pn;
	p->last = last;
	p->msdu_num = 1;
	ro->buff_cnt++;
	return 0;
}
/* reorder_msdu_process for one MSDU of an active session (MSDU NULL: a
 * filter event's placeholder). 0 when it went out or is held; -EINVAL
 * when it was freed: below the window, or its slot holds another MPDU.
 */
static inline int wcn_ro_insert(struct wcn_ro *ro, const struct wcn_ro_ops *ops,
				unsigned short seq, __u64 pn, _Bool last,
				void *msdu, unsigned long now)
{
	unsigned short old = ro->win_start;
	int ret = -EINVAL;

	seq &= WCN_SEQ_MASK;
	if (seq == ro->win_start && !ro->buff_cnt && last) {
		struct wcn_ro_pkt p = { msdu, msdu, pn, seq, 1, 1 };

		ro->win_start = wcn_seq_add(ro->win_start, 1);
		ro->win_limit = wcn_seq_add(ro->win_limit, 1);
		ro->win_tail = wcn_seq_sub(ro->win_start, 1);
		ops->out(ops->ctx, ro, &p);
		return 0;
	}
	if (wcn_seq_leq(ro->win_start, seq)) {
		if (!wcn_seq_leq(seq, ro->win_limit)) {
			/* greater_than_seqhi: the window ends at SEQ. */
			unsigned short start = wcn_seq_sub(seq, ro->win_size - 1);

			wcn_ro_with_gap(ro, ops, start);
			wcn_ro_advance(ro, ops, start);
		}
		ret = wcn_ro_put(ro, ops, seq, pn, last, msdu);
		if (!ret && wcn_seq_leq(ro->win_tail, seq))
			ro->win_tail = seq;
	}
	if (ret) {
		if (msdu)
			ops->drop(ops->ctx, msdu);
		if (!ro->buff_cnt) {
			ro->armed = 0;
			ro->timeouts = 0;
		}
		return ret;
	}
	if (last && seq == ro->win_start) {
		wcn_ro_advance(ro, ops, ro->win_start);
		wcn_ro_mod_timer(ro, now);
	} else if (!ro->armed || old != ro->win_start) {
		wcn_ro_mod_timer(ro, now);
	}
	return 0;
}
/* wlan_bar_event: the sender moved its window start to SEQ. */
static inline void wcn_ro_bar(struct wcn_ro *ro, const struct wcn_ro_ops *ops,
			      unsigned short seq, unsigned long now)
{
	seq &= WCN_SEQ_MASK;
	if (!ro->active || wcn_seq_leq(seq, ro->win_start))
		return;
	wcn_ro_with_gap(ro, ops, seq);
	wcn_ro_advance(ro, ops, seq);
	wcn_ro_mod_timer(ro, now);
}
/* ba_reorder_timeout, once the period has run out with MPDUs held: send
 * everything up to the first complete MPDU, then what is in order. 1
 * when the session gives up (more than WCN_RO_MAX_TIMEOUTS in a row; the
 * vendor then sends DELBA): here it also delivers what it holds in
 * order and frees the rest at once (the vendor leaves them to DELBA).
 */
static inline int wcn_ro_timeout(struct wcn_ro *ro,
				 const struct wcn_ro_ops *ops,
				 unsigned long now)
{
	unsigned short seq;

	if (!ro->armed || (long)(now - ro->deadline) < 0)
		return 0;
	ro->armed = 0;
	if (!ro->active || !ro->buff_cnt)
		return 0;
	for (seq = ro->win_start; wcn_seq_leq(seq, ro->win_tail);
	     seq = wcn_seq_add(seq, 1))
		if (ro->pkt[seq & ro->mask].last)
			break;
	wcn_ro_with_gap(ro, ops, seq);
	wcn_ro_advance(ro, ops, seq);
	if (++ro->timeouts > WCN_RO_MAX_TIMEOUTS) {
		wcn_ro_stop(ro, ops);
		return 1;
	}
	wcn_ro_mod_timer(ro, now);
	return 0;
}

/* Event 131 (WIFI_EVENT_MGMT_FRAME) body after the 12-byte header,
 * cdba942 cmdevt.c sprdwl_event_frame type 4: channel, s8 signal,
 * reserved, BSSID, LE16 length, then a beacon or probe response of that
 * length (at least 36 bytes). 0 with *len set; 1 for another frame type
 * (not a scan result); -EPROTO if malformed.
 */
static inline int wcn_scan_bss(const unsigned char *p, unsigned int n,
			       unsigned int *len)
{
	unsigned int fc;

	if (n < 12)
		return -EPROTO;
	if (p[0] != 4)
		return 1;
	*len = p[10] | p[11] << 8;
	if (*len != n - 12 || *len < 36)
		return -EPROTO;
	fc = p[12] | p[13] << 8;
	/* IEEE80211_FCTL_FTYPE | STYPE: management beacon or probe response */
	if ((fc & 0xfc) != 0x80 && (fc & 0xfc) != 0x50)
		return -EPROTO;
	return 0;
}

/* CONNECT parameters as cfg80211 passes them (struct
 * cfg80211_connect_params), reduced to what the firmware path tests.
 * Suite selectors (IEEE 802.11 9.4.2.24) and the nl80211 values the
 * check uses; fullmac.c checks them against the kernel's at build time.
 */
#define WCN_SUITE_CCMP		0x000fac04
#define WCN_AKM_PSK		0x000fac02
#define WCN_WPA_VERSION_2	2	/* NL80211_WPA_VERSION_2 */
#define WCN_MFP_NO		0	/* NL80211_MFP_NO */
#define WCN_AUTH_OPEN		0	/* NL80211_AUTHTYPE_OPEN_SYSTEM */
#define WCN_AUTH_AUTOMATIC	10	/* NL80211_AUTHTYPE_AUTOMATIC in 7.3.6 */
struct wcn_connect_req {
	unsigned int wpa_versions, n_akm, akm0, n_pairwise, pairwise0, group,
		mfp, auth_type, key_len, ssid_len, ie_len;
	_Bool bssid_invalid, over_nl80211;
};

/* The first check that refuses a CONNECT, or NULL. The firmware path is
 * WPA2-PSK with CCMP (con[12..14] 0x84 0x84 0x82), open authentication,
 * no MFP (no BIP cipher, no IGTK), EAPOL on the data path.
 * Daily, cdba942 cfg80211.c sprdwl_cfg80211_connect: only akm_suites[0]
 * reaches the firmware; any further AKMs are ignored. wpa_supplicant 2.11
 * puts the AKM it selected for this BSS first and adds the profile's
 * other cross-AKMs (PSK-SHA256, SAE) after it (wpas_update_allowed_key_mgmt,
 * up to max_num_akm_suites, 2 by default), and builds its RSN element
 * for the first one. So the first must be PSK; the rest are accepted.
 * Without daily (stage 5): exactly one AKM, PSK.
 */
static inline const char *wcn_connect_refusal(const struct wcn_connect_req *c,
					      _Bool daily)
{
	if (c->wpa_versions != WCN_WPA_VERSION_2)
		return "WPA version not 2";
	if (daily ? c->n_akm < 1 : c->n_akm != 1)
		return "AKM count";
	if (c->akm0 != WCN_AKM_PSK)
		return "selected AKM not PSK";
	if (c->n_pairwise != 1 || c->pairwise0 != WCN_SUITE_CCMP)
		return "pairwise cipher not one CCMP";
	if (c->group != WCN_SUITE_CCMP)
		return "group cipher not CCMP";
	if (c->mfp != WCN_MFP_NO)
		return "MFP not NO";
	if (c->key_len)
		return "static key";
	if (c->auth_type != WCN_AUTH_OPEN && c->auth_type != WCN_AUTH_AUTOMATIC)
		return "auth type";
	if (!c->ssid_len || c->ssid_len > 32)
		return "SSID length";
	if (c->ie_len > 512)
		return "IE length";
	if (c->bssid_invalid)
		return "BSSID not valid";
	if (c->over_nl80211)
		return "control port over nl80211";
	return 0;
}

/* The RSN capabilities field of the first RSN element (ID 48) in IES,
 * 0..0xffff, or -1 if there is no RSN element or it ends before the
 * field. For the log only (MFPC is bit 7, MFPR bit 6).
 */
static inline int wcn_rsn_capab(const unsigned char *ie, unsigned int len)
{
	while (len >= 2 && ie[1] <= len - 2) {
		if (ie[0] == 48) {
			const unsigned char *p = ie + 2;
			unsigned int n = ie[1], off = 8, cnt;

			/* version, group suite, pairwise count + suites */
			if (n < off)
				return -1;
			cnt = p[6] | p[7] << 8;
			off += 4 * cnt;
			if (n < off + 2)
				return -1;
			cnt = p[off] | p[off + 1] << 8;
			off += 2 + 4 * cnt;
			if (n < off + 2)
				return -1;
			return p[off] | p[off + 1] << 8;
		}
		len -= 2 + ie[1];
		ie += 2 + ie[1];
	}
	return -1;
}

/* Daily SCAN SSID list, cdba942 cfg80211.c sprdwl_cfg80211_scan and
 * cmdevt.c sprdwl_scan: the first nine of the request's SSIDs, wildcards
 * (length 0) left out, each as length byte then SSID bytes; the list sits
 * between the LE16 ssid_len field and the 5 GHz channel count. The same
 * layout as struct cfg80211_ssid (fullmac.c checks it). Returns the list
 * length (0: wildcards only), or -EINVAL / -E2BIG.
 */
#define WCN_SCAN_SSIDS 9
struct wcn_ssid {
	unsigned char ssid[32];
	unsigned char ssid_len;
};
static inline int wcn_scan_ssid_list(unsigned char *out, unsigned int size,
				     const struct wcn_ssid *ssids,
				     unsigned int n)
{
	unsigned int used = 0;

	if (n > WCN_SCAN_SSIDS)
		n = WCN_SCAN_SSIDS;
	for (unsigned int i = 0; i < n; i++) {
		unsigned int len = ssids[i].ssid_len;

		if (!len)
			continue;
		if (len > 32)
			return -EINVAL;
		if (size - used < 1 + len)
			return -E2BIG;
		out[used++] = len;
		for (unsigned int j = 0; j < len; j++)
			out[used++] = ssids[i].ssid[j];
	}
	return used;
}

/* Same 16-byte key, without an early exit. */
static inline int wcn_key_equal(const unsigned char *a, const unsigned char *b)
{
	unsigned char d = 0;

	for (int i = 0; i < 16; i++)
		d |= a[i] ^ b[i];
	return !d;
}
#endif
