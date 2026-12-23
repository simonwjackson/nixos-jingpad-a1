/* SPDX-License-Identifier: GPL-2.0-only */
/* Offline cases for tx-push.h, the daily TX accounting of datapath.c:
 * TX buffers (credit) and their returns, address lists and pushes on
 * port 2 (one in flight, three waiting), the TX queue's stop and wake
 * points and the 4 s stale drop; then a model of datapath.c's dp_tx,
 * dp_tx_complete and TX returns over many rounds, with the returns
 * decoded by addr-list.h as the station decodes them. Then tx-ba.h:
 * event 245 bodies (the station table) and the TX block-ack request
 * rule, the TID of a frame and the ADDBA_REQ body.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/tx-push.h"
#include "../src/tx-ba.h"

static void pool_cases(void)
{
	static struct wcn_tx_pool p;
	int k, seen[TX_SLOTS] = { 0 };

	wcn_tx_pool_init(&p);
	assert(wcn_tx_credit(&p) == TX_SLOTS - 1 && !wcn_tx_out(&p));
	/* Every buffer but the command one, each once. */
	for (unsigned int i = 0; i < WCN_TX_CREDIT; i++) {
		k = wcn_tx_get(&p);
		assert(k >= 0 && k != WCN_TX_CMD_SLOT && !seen[k]);
		seen[k] = 1;
	}
	assert(k == WCN_TX_CREDIT - 1);
	assert(wcn_tx_get(&p) == -1 && !wcn_tx_credit(&p));
	assert(!wcn_tx_put(&p, 7) && wcn_tx_credit(&p) == 1);
	assert(wcn_tx_put(&p, 7) == -EPROTO);		/* twice */
	assert(wcn_tx_put(&p, WCN_TX_CMD_SLOT) == -EPROTO);
	assert(wcn_tx_put(&p, TX_SLOTS) == -EPROTO);
	assert(wcn_tx_get(&p) == 7 && wcn_tx_out(&p) == WCN_TX_CREDIT);
}

static void push_cases(void)
{
	static struct wcn_tx_pool p;
	struct wcn_push *q;

	wcn_tx_pool_init(&p);
	assert(wcn_push_lists(1) == 1 && wcn_push_lists(96) == 1 &&
	       wcn_push_lists(97) == 2 && wcn_push_lists(WCN_TX_CREDIT) == 5);
	assert(!wcn_push_room(&p, 0) && !wcn_push_room(&p, WCN_PUSH_LISTS + 1));
	assert(!wcn_push_next(&p, 0) && !wcn_push_current(&p));
	assert(wcn_push_complete(&p, 1) == -EPROTO);	/* nothing posted */
	/* Four pushes: one in flight, three waiting; a fifth has no room. */
	assert(wcn_push_add(&p, 5, 0, 400) == 0);
	assert(wcn_push_add(&p, 1, 1, 100) == 5);
	assert(wcn_push_add(&p, 5, 0, 480) == 6);
	assert(wcn_push_add(&p, 5, 0, 480) == 11);
	assert(wcn_push_add(&p, 1, 1, 100) == -1 && p.lists_used == 16);
	q = wcn_push_next(&p, 10);
	assert(q && q->first == 0 && q->lists == 5 && q->posted_at == 10);
	assert(!wcn_push_next(&p, 11));			/* one in flight */
	assert(wcn_push_list(q, 4) == 4);
	/* Its lists finish in two completions; more than posted is wrong. */
	assert(wcn_push_complete(&p, 3) == 0 && p.lists_used == 16);
	assert(wcn_push_complete(&p, 3) == -EPROTO);
	assert(wcn_push_complete(&p, 2) == 1 && p.lists_used == 11 &&
	       p.pushes == 3 && !p.in_flight);
	assert(wcn_push_complete(&p, 1) == -EPROTO);	/* none in flight */
	/* The next is the MH push, in order. */
	q = wcn_push_next(&p, 20);
	assert(q && q->mh && q->first == 5 && q->lists == 1);
	assert(wcn_push_complete(&p, 1) == 1);
	/* List indexes wrap around the 32 list buffers. */
	assert(wcn_push_add(&p, 5, 0, 1) == 16 && wcn_push_add(&p, 5, 0, 1) == 21);
	assert(wcn_push_add(&p, 1, 0, 1) == -1);	/* four pushes */
	q = wcn_push_next(&p, 30);
	assert(q->first == 6 && wcn_push_complete(&p, 5) == 1);
	q = wcn_push_next(&p, 31);
	assert(q->first == 11 && wcn_push_complete(&p, 5) == 1);
	assert(wcn_push_add(&p, 5, 0, 1) == 26 && wcn_push_add(&p, 5, 0, 1) == 31);
	q = wcn_push_next(&p, 32);
	assert(q->first == 16 && wcn_push_complete(&p, 5) == 1);
	q = wcn_push_next(&p, 33);
	assert(q->first == 21 && wcn_push_complete(&p, 5) == 1);
	q = wcn_push_next(&p, 34);
	assert(q->first == 26 && wcn_push_complete(&p, 5) == 1);
	q = wcn_push_next(&p, 35);
	assert(q->first == 31 && wcn_push_list(q, 1) == 0 &&
	       wcn_push_list(q, 4) == 3);
	assert(wcn_push_complete(&p, 5) == 1 && !p.lists_used && !p.pushes);
}

static void queue_cases(void)
{
	assert(!wcn_txq_stop(WCN_TXQ_CAP - 1) && wcn_txq_stop(WCN_TXQ_CAP));
	assert(!wcn_txq_wake(WCN_TXQ_CAP - 2) && wcn_txq_wake(WCN_TXQ_CAP - 3));
	/* handle_tx_timeout: l_num * l_num / maxnum, all at most. */
	assert(wcn_tx_stale_drop(0) == 0 && wcn_tx_stale_drop(31) == 0);
	assert(wcn_tx_stale_drop(32) == 1 && wcn_tx_stale_drop(100) == 9);
	assert(wcn_tx_stale_drop(512) == 256);
	assert(wcn_tx_stale_drop(WCN_TXQ_CAP) == WCN_TXQ_CAP);
	assert(wcn_tx_stale_drop(4 * WCN_TXQ_CAP) == 4 * WCN_TXQ_CAP);
}

/* datapath.c over many rounds with a firmware that finishes pushes and
 * returns buffers in its own order: what dp_tx sends never exceeds the
 * credit, one push is in flight at most, every frame comes back once.
 */
#define BASE 0x8100101000ULL
static unsigned int rng = 12345;
static unsigned int roll(unsigned int n)
{
	rng = rng * 1103515245u + 12345u;
	return (rng >> 16) % n;
}
static void model_cases(void)
{
	static struct wcn_tx_pool p;
	static unsigned short list_frames[WCN_PUSH_LIST_SLOTS][WCN_PUSH_LIST_ADDRS];
	static unsigned short list_n[WCN_PUSH_LIST_SLOTS];
	static unsigned short fw[TX_SLOTS];	/* sent, not yet returned */
	static struct wcn_returns r;
	unsigned int queued = 20000, sent = 0, returned = 0, nfw = 0;
	unsigned int max_in_flight = 0, rounds = 0;
	__u64 rxposted[WCN_WORDS(RX_SLOTS)] = { 0 };

	wcn_tx_pool_init(&p);
	while ((queued || wcn_tx_out(&p)) && rounds < 200000) {
		rounds++;
		/* dp_tx */
		while (queued && p.pushes < WCN_PUSHES) {
			unsigned int room = WCN_PUSH_LIST_SLOTS - p.lists_used;
			unsigned int max = wcn_tx_credit(&p), n, lists, i, k;
			int first;

			if (room > WCN_PUSH_LISTS)
				room = WCN_PUSH_LISTS;
			if (max > room * WCN_PUSH_LIST_ADDRS)
				max = room * WCN_PUSH_LIST_ADDRS;
			if (!max)
				break;
			n = queued < max ? queued : max;
			lists = wcn_push_lists(n);
			first = wcn_push_add(&p, lists, 0, n);
			assert(first >= 0);
			for (k = 0, i = 0; k < lists; k++) {
				unsigned int l = (first + k) % WCN_PUSH_LIST_SLOTS;

				list_n[l] = 0;
				while (i < n && list_n[l] < WCN_PUSH_LIST_ADDRS) {
					int b = wcn_tx_get(&p);

					assert(b >= 0);
					list_frames[l][list_n[l]++] = b;
					i++;
				}
			}
			queued -= n;
			sent += n;
			wcn_push_next(&p, rounds);
		}
		assert(p.lists_used <= WCN_PUSH_LIST_SLOTS);
		assert(wcn_tx_credit(&p) + wcn_tx_out(&p) == WCN_TX_CREDIT);
		max_in_flight = p.in_flight > max_in_flight ? p.in_flight : max_in_flight;
		/* dp_tx_complete: some lists of the push in flight finish. */
		if (p.in_flight && roll(3)) {
			struct wcn_push *q = wcn_push_current(&p);
			unsigned int left = q->lists - p.done, n = 1 + roll(left);

			for (unsigned int k = p.done; k < p.done + n; k++) {
				unsigned int l = wcn_push_list(q, k);

				for (unsigned int j = 0; j < list_n[l]; j++)
					fw[nfw++] = list_frames[l][j];
			}
			if (wcn_push_complete(&p, n) == 1)
				wcn_push_next(&p, rounds);
		}
		/* A TX return of up to 32 buffers the firmware holds, as the
		 * wire carries it (Ethernet start: base + 16).
		 */
		if (nfw && roll(2)) {
			unsigned char msg[7 + 5 * 32];
			const struct wcn_pool rxp = { BASE, WCN_RX_STRIDE, RX_SLOTS, rxposted };
			const struct wcn_pool txp = { BASE, WCN_TX_STRIDE, TX_SLOTS, p.busy };
			unsigned int n = 1 + roll(nfw < 32 ? nfw : 32);

			memset(msg, 0, 7);
			msg[0] = 4;
			msg[3] = n;
			for (unsigned int i = 0; i < n; i++) {
				unsigned int j = roll(nfw);
				unsigned long long a = BASE + (unsigned long long)fw[j] * WCN_TX_STRIDE + 16;

				for (unsigned int b = 0; b < 5; b++)
					msg[7 + 5 * i + b] = a >> (8 * b);
				fw[j] = fw[--nfw];
			}
			assert(!wcn_decode_returns(msg, 7 + 5 * n, &rxp, &txp, &r) &&
			       r.nr == n);
			for (unsigned int i = 0; i < r.nr; i++)
				assert(!wcn_tx_put(&p, r.slot[i]));
			returned += n;
			/* the same return again is refused before any change */
			assert(wcn_decode_returns(msg, 7 + 5 * n, &rxp, &txp, &r));
		}
	}
	assert(!queued && sent == 20000 && returned == sent && !wcn_tx_out(&p));
	assert(!p.pushes && !p.lists_used && max_in_flight == 1);
}

static void lut_cases(void)
{
	/* ctx 1, ADD, index 6, ra, ht 1, vht 1: the a test run association. */
	unsigned char add[WCN_LUT_BODY] = { 1, WCN_LUT_ADD, 6, 0x02, 1, 2, 3, 4, 5, 1, 1 };
	unsigned char longer[WCN_LUT_BODY + 4] = { 1, WCN_LUT_DEL, 6 };
	struct wcn_lut_event ev;

	assert(!wcn_lut_parse(add, sizeof(add), &ev));
	assert(ev.ctx == 1 && ev.action == WCN_LUT_ADD && ev.index == 6 &&
	       ev.ra[0] == 0x02 && ev.ra[5] == 5 && ev.ht == 1 && ev.vht == 1);
	assert(wcn_lut_effect(&ev, 1, 0) == WCN_LUT_SET);
	assert(wcn_lut_effect(&ev, 1, 7) == WCN_LUT_SET);	/* a new entry */
	assert(wcn_lut_effect(&ev, 0, 0) == WCN_LUT_IGNORE);	/* other ctx */
	/* Too short: the vendor ignores it ("too short!"), so do we. */
	assert(wcn_lut_parse(add, WCN_LUT_BODY - 1, &ev) == -EPROTO);
	/* Longer bodies are read (sprdwl_event_sta_lut checks len < 11). */
	assert(!wcn_lut_parse(longer, sizeof(longer), &ev));
	assert(wcn_lut_effect(&ev, 1, 6) == WCN_LUT_CLEAR);
	assert(wcn_lut_effect(&ev, 1, 7) == WCN_LUT_IGNORE);	/* not ours */
	assert(wcn_lut_effect(&ev, 1, 0) == WCN_LUT_IGNORE);	/* none held */
	/* DEL of a firmware entry (0-5), as a CLOSE may send: ignored. */
	for (unsigned int i = 0; i < WCN_LUT_FIRST_PEER; i++) {
		longer[2] = i;
		assert(!wcn_lut_parse(longer, sizeof(longer), &ev));
		assert(wcn_lut_effect(&ev, 1, 6) == WCN_LUT_IGNORE);
		assert(wcn_lut_effect(&ev, 1, 0) == WCN_LUT_IGNORE);
		add[2] = i;
		assert(!wcn_lut_parse(add, sizeof(add), &ev));
		assert(wcn_lut_effect(&ev, 1, 6) == WCN_LUT_IGNORE);
	}
	/* UPD: sessions end, then the entry is set. */
	add[1] = WCN_LUT_UPD;
	add[2] = 9;
	assert(!wcn_lut_parse(add, sizeof(add), &ev));
	assert(wcn_lut_effect(&ev, 1, 6) == WCN_LUT_RESET);
	/* Beyond MAX_LUT_NUM, or an unknown action: ignored. */
	add[2] = WCN_LUT_MAX;
	assert(!wcn_lut_parse(add, sizeof(add), &ev));
	assert(wcn_lut_effect(&ev, 1, 6) == WCN_LUT_IGNORE);
	add[1] = 3;
	add[2] = 6;
	assert(!wcn_lut_parse(add, sizeof(add), &ev));
	assert(wcn_lut_effect(&ev, 1, 6) == WCN_LUT_IGNORE);
}

/* An Ethernet frame with IPv4 TOS or IPv6 traffic class TC. */
static unsigned char tid_of(int v6, unsigned char tc)
{
	unsigned char f[64] = { 0 };

	f[12] = v6 ? 0x86 : 0x08;
	f[13] = v6 ? 0xdd : 0x00;
	if (v6) {
		f[14] = 0x60 | tc >> 4;
		f[15] = (tc & 15) << 4;
	} else {
		f[14] = 0x45;
		f[15] = tc;
	}
	return wcn_tx_tid(f, sizeof(f));
}

static void txba_cases(void)
{
	static const unsigned char want_tid[8] = { 0, 1, 1, 0, 4, 4, 6, 6 };
	unsigned char vlan[20] = { [12] = 0x81, [13] = 0x00, [14] = 5 << 5 };
	unsigned char arp[60] = { [12] = 0x08, [13] = 0x06, [14] = 0x00, [15] = 0xe0 };
	unsigned char ra[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 }, b[WCN_ADDBA_BODY];
	struct wcn_txba t;
	const unsigned long retry = 300;

	for (unsigned int c = 0; c < 8; c++) {
		assert(tid_of(0, c << 5) == want_tid[c]);
		assert(tid_of(0, c << 5 | 0x1f) == want_tid[c]);	/* low bits */
		assert(tid_of(1, c << 5) == want_tid[c]);
	}
	assert(wcn_tx_tid(vlan, sizeof(vlan)) == 5);
	assert(wcn_tx_tid(arp, sizeof(arp)) == 0);	/* not IP: TOS 0 */
	assert(wcn_tx_tid(arp, 15) == 0);			/* too short */

	/* No request before the 10th frame, nor without IP or HT. */
	memset(&t, 0, sizeof(t));
	t.ht = 1;
	for (unsigned int i = 0; i < 20; i++)
		assert(!wcn_txba_frame(&t, 0, 1000 + i, retry));
	assert(t.tx_num == 20 && !t.want);
	t.ip = 1;
	t.ht = 0;
	assert(!wcn_txba_frame(&t, 0, 1100, retry));
	t.ht = 1;
	memset(&t, 0, sizeof(t));
	t.ip = t.ht = 1;
	for (unsigned int i = 1; i <= 9; i++)
		assert(!wcn_txba_frame(&t, 0, 1000, retry));
	assert(wcn_txba_frame(&t, 0, 1000, retry) == 1);	/* the 10th */
	assert(t.want == 1 && t.done == 1 && t.asked_at[0] == 1000);
	/* Once per TID while its request or session stands. */
	for (unsigned int i = 0; i < 1000; i++)
		assert(!wcn_txba_frame(&t, 0, 1000 + 10 * i, retry));
	/* Another TID asks on its first frame after the 9. */
	assert(wcn_txba_frame(&t, 6, 1001, retry) == 1 && t.want == 0x41);
	assert(!wcn_txba_frame(&t, 8, 1002, retry));	/* no TID 8 */
	/* A failed answer: again only 3 s after the last request. */
	wcn_txba_result(&t, 0, 0);
	assert(!(t.done & 1));
	assert(!wcn_txba_frame(&t, 0, 1000 + retry, retry));
	assert(wcn_txba_frame(&t, 0, 1001 + retry, retry) == 1);
	assert(t.asked_at[0] == 1001 + retry);
	/* Success keeps the TID; a DELTXBA (result false) frees it. */
	wcn_txba_result(&t, 6, 1);
	assert(t.done & 0x40);
	assert(!wcn_txba_frame(&t, 6, 100000, retry));
	wcn_txba_result(&t, 6, 0);
	assert(wcn_txba_frame(&t, 6, 100000, retry) == 1);
	/* jiffies wrap: the time compare is signed. */
	memset(&t, 0, sizeof(t));
	t.ip = t.ht = 1;
	t.tx_num = 9;
	assert(wcn_txba_frame(&t, 4, (unsigned long)-10, retry) == 1);
	wcn_txba_result(&t, 4, 0);
	assert(!wcn_txba_frame(&t, 4, 100, retry));
	assert(wcn_txba_frame(&t, 4, retry, retry) == 1);

	/* host_addba_param: lut, ra, token 1, param, timeout 0. Param of
	 * TID 6: policy bit 1, TID << 2, 64 << 6 = 0x101a.
	 */
	wcn_addba_body(b, 6, ra, 6);
	assert(b[0] == 6 && !memcmp(b + 1, ra, 6) && b[7] == 1);
	assert(b[8] == 0x1a && b[9] == 0x10 && !b[10] && !b[11]);
	wcn_addba_body(b, 9, ra, 0);
	assert(b[0] == 9 && b[8] == 0x02 && b[9] == 0x10);
}

int main(void)
{
	pool_cases();
	push_cases();
	queue_cases();
	model_cases();
	lut_cases();
	txba_cases();
	puts("check-push: TX buffers, pushes on port 2, queue stop/wake and stale drop, 20000-frame push/return model, event 245 bodies, TX block-ack rule, TID and ADDBA body passed");
	return 0;
}
