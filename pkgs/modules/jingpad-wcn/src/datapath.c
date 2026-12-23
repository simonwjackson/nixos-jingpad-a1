// SPDX-License-Identifier: GPL-2.0-only
/* The daily data path, after
 * cdba942 marlin3_pcie and the 4.14 e81d25a4 pcie/edma_engine.c:
 *
 * - Ports 2 to 4 (channels 10, 9, 11) are rings that NAPI owns: port 2
 *   carries address-list pushes (TX frames, MH RX refills), one in
 *   flight and three waiting (tx-push.h); ports 3 and 4 keep 100 RX
 *   descriptors posted each (pcie_hif_ops pool_size).
 * - A TX completion never blocks anything: NAPI frees the lists of the
 *   finished push and posts the next; a TX return frees the buffers.
 *   A slow push is logged, never fatal.
 * - Frames reach the stack through GRO from NAPI; inside a block-ack
 *   session they pass a reorder buffer per TID (station-rx.h wcn_ro,
 *   reorder.c) and then the PN replay check.
 * - The worker (fullmac.c) keeps ports 0 and 1, the commands, the
 *   command-path frames, events and BA responses, and kicks NAPI every
 *   10 ms, so a lost MSI costs at most that (seen: a finished channel-10
 *   list whose completion was never signalled).
 * - NAPI runs in its own thread on the Cortex-A75 cores, as the vendor
 *   runs RX in its RX_THREAD and RX_NET_QUEUE kthreads at nice -20
 *   (rx_msg_sc2355.c, SPLIT_STACK): in softirq it would run on the CPU
 *   that takes the PCIe MSI, CPU0, an A55.
 * - The arena is coherent memory, which this non-coherent PCIe host maps
 *   uncached: every RX message and MH buffer is read with one memcpy per
 *   message, descriptor pair and frame, and parsed from the copies.
 */
#include <linux/of.h>
#include <linux/sched.h>
#include <linux/sched/clock.h>
#include "station.h"
#define CTX(s) ((s)->control->ctx)
#define HIF(s) ((s)->control->transport)
#define RX_CAP 1676
#define DP_PUSH_SLOW_MS 200	/* e81d25a4 EDMA_WIFI_TX_TIMER_INTERVAL_MS */
#define DP_RO_PERIOD_MS 100	/* reorder.h RX_BA_LOSS_RECOVERY_TIMEOUT */
#define DP_CMD_QUEUE_MAX 64
#define DP_TXBA_RETRY msecs_to_jiffies(WCN_ADDBA_RETRY_MS)

static const char *const dp_where[] = {
	NULL, NULL, "port 2 (channel 10) ring", "port 3 (channel 9) ring",
	"port 4 (channel 11) ring" };

static void dp_notify(void *arg)
{
	struct station *s = arg;

	if (READ_ONCE(s->napi_on))
		napi_schedule(&s->napi);
}

static void ro_link(void *tail, void *msdu)
{
	((struct sk_buff *)tail)->next = msdu;
}
static void ro_drop(void *ctx, void *head)
{
	kfree_skb_list(head);
}
/* One MPDU of a session, in sequence order: the PN replay check of its
 * key/TID (reorder.c send_reorder_skb, replay_detection), then its MSDUs.
 */
static void ro_out(void *ctx, struct wcn_ro *ro, struct wcn_ro_pkt *p)
{
	struct station *s = ctx;
	unsigned int tid = ro - s->ro;
	struct sk_buff *skb = p->head, *next;
	u64 last = s->pn[0][tid];

	if (!skb)
		return;
	if (!wcn_rx_pn_accept(&s->pn[0][tid], &s->pn_reset[0][tid], p->pn)) {
		fullmac_note_pn_drop(s, NULL, 0, tid, p->seq, p->pn, last,
				     p->msdu_num, false);
		kfree_skb_list(skb);
		s->wdev.netdev->stats.rx_dropped += p->msdu_num;
		return;
	}
	s->rx_seq[0][tid] = p->seq;
	for (; skb; skb = next) {
		next = skb->next;
		skb->next = NULL;
		fullmac_rx_out(s, skb, 0);
	}
}

/* Post the next waiting push on port 2 when none is in flight. */
static int dp_push_post(struct station *s)
{
	struct wcn_push *q = wcn_push_next(&s->txp, jiffies);
	unsigned char list[WCN_PUSH_LISTS];
	unsigned short len[WCN_PUSH_LISTS];
	unsigned int k;
	int ret;

	if (!q)
		return 0;
	for (k = 0; k < q->lists; k++) {
		list[k] = wcn_push_list(q, k);
		len[k] = s->list_len[list[k]];
	}
	s->push_slow_noted = false;
	ret = wcn_ring_tx_post(HIF(s), 2, list, len, q->lists);
	return ret ? fullmac_fail(s, ret, "port 2 push") : 0;
}

/* cdba942 mm.c mm_w_addr_buf, rx_msg_sc2355.c sprdwl_mm_fill_buffer: a
 * list goes out when it holds SPRDWL_MAX_ADD_MH_BUF_ONCE returned
 * buffers (header 0x0c: type 4, reserv 1; TLV type 0, count); none
 * while the mode closes. MAX lists in one push (5 at OPEN, as
 * sprdwl_mm_fill_all_buffer pushes them together).
 */
static int dp_mh_lists(struct station *s, unsigned int max)
{
	unsigned int lists = min(max, s->rx_npending / RX_BATCH), k, i;
	int first;

	if (!lists || s->closing)
		return 0;
	first = wcn_push_add(&s->txp, lists, true, lists * RX_BATCH);
	if (first < 0) {
		s->mh_waits++;
		return 0;
	}
	for (k = 0; k < lists; k++) {
		unsigned int l = (first + k) % WCN_PUSH_LIST_SLOTS;
		u8 *p = wcn_list(HIF(s), l);

		p[0] = 12;
		p[1] = 0;
		p[2] = RX_BATCH;
		for (i = 0; i < RX_BATCH; i++) {
			unsigned int slot = s->rx_pending[k * RX_BATCH + i];
			u64 a;
			u8 *buf = wcn_packet(HIF(s), true, slot, &a);

			/* data_write_done (deliver) must come from this use */
			memset(buf, 0, 64);
			put_unaligned_le32(a, p + 3 + 5 * i);
			p[3 + 5 * i + 4] = a >> 32;
			wcn_set(s->rx_posted, slot);
		}
		s->list_len[l] = 3 + 5 * RX_BATCH;
		s->rx_lists++;
		s->rx_addrs += RX_BATCH;
	}
	s->rx_npending -= lists * RX_BATCH;
	memmove(s->rx_pending, s->rx_pending + lists * RX_BATCH,
		s->rx_npending * sizeof(s->rx_pending[0]));
	return 1;
}

int datapath_refill(struct station *s)
{
	while (s->rx_npending >= RX_BATCH && dp_mh_lists(s, 1))
		;
	return dp_push_post(s);
}

/* Port 2: the finished lists of the push in flight (all of them, or
 * none yet: one push at a time), then the next push. A push still out
 * after DP_PUSH_SLOW_MS gets one register line (the first 8 per open);
 * e81d25a4 edma_wf_tx_timer_expire only dumps the registers too.
 */
static int dp_tx_complete(struct station *s, bool kicked)
{
	struct wcn_push *q = wcn_push_current(&s->txp);
	int n = wcn_ring_ready(HIF(s), 2), ret, k;
	unsigned int len, ms;

	if (n < 0)
		return fullmac_fail(s, n, dp_where[2]);
	if (n && kicked && wcn_irq_count(HIF(s), 2) == s->irq_seen[2])
		s->dp_no_irq[2]++;
	s->irq_seen[2] = wcn_irq_count(HIF(s), 2);
	if (!q) {
		if (n)
			return fullmac_fail(s, -EPROTO, "port 2 completion with no push");
		return 0;
	}
	ms = jiffies_to_msecs(jiffies - q->posted_at);
	if (!n) {
		if (ms >= DP_PUSH_SLOW_MS && !s->push_slow_noted) {
			s->push_slow_noted = true;
			if (s->push_slow++ < 8)
				wcn_ring_log(HIF(s), 2, q->mh ?
					     "push of MH lists not finished after 200 ms" :
					     "push of TX lists not finished after 200 ms");
		}
		return 0;
	}
	for (k = 0; k < n; k++)
		wcn_ring_take(HIF(s), 2, &len);
	ret = wcn_push_complete(&s->txp, n);
	if (ret < 0)
		return fullmac_fail(s, ret, "port 2 completion of lists never posted");
	if (!ret)
		return 0;
	s->pushes_done++;
	s->push_lists += n;
	s->push_longest_ms = max(s->push_longest_ms, ms);
	if (s->push_slow_noted && s->push_slow <= 8)
		dev_info(&s->control->pdev->dev,
			 "push on port 2 finished after %u ms (%u lists, %u frames)\n",
			 ms, q->lists, q->frames);
	return dp_push_post(s);
}

/* TX returns (sprdwl_tx_free_pcie_data): the buffers are free again. */
int datapath_tx_returns(struct station *s, const struct wcn_returns *r)
{
	unsigned int i;

	for (i = 0; i < r->nr; i++)
		if (wcn_tx_put(&s->txp, r->slot[i]))
			return fullmac_proto(s, "TX return of a buffer not out");
	s->tx_returns += r->nr;
	return 0;
}

/* One frame into a free TX buffer: its index, or -1 when it was dropped
 * (no association, no key yet, a bad length). The header is the one the
 * stage-5 transmit sends (cdba942 tx_msdu_dscr), the frame after it,
 * with msdu_tid from the IP TOS (sprdwl_tx_msg_func). Each frame counts
 * toward the TX block-ack request of its TID (prepare_addba, tx-ba.h);
 * *ADDBA is set when one is due.
 */
static int dp_tx_frame(struct station *s, struct sk_buff *skb, bool *addba)
{
	unsigned char tid, eth[16];
	u64 a;
	u8 *p;
	int k;

	if (!s->connected || !s->lut || !ether_addr_equal(s->bssid, s->peer) ||
	    !s->ptk || skb->len < ETH_HLEN || skb->len > ETH_FRAME_LEN)
		goto drop;
	k = wcn_tx_get(&s->txp);
	if (k < 0)
		goto drop;
	p = wcn_packet(HIF(s), false, k, &a);
	if (skb_copy_bits(skb, 0, p + 16, skb->len)) {
		wcn_tx_put(&s->txp, k);
		goto drop;
	}
	put_unaligned_le32(a, p);
	p[4] = a >> 32;
	memset(p + 5, 0, 11);
	p[5] = CTX(s) << 5 | 2;
	p[6] = 11;
	p[7] = skb->protocol == htons(ETH_P_ARP) ? 4 : 0;
	put_unaligned_le16(skb->len, p + 8);
	/* From the skb, not the uncached TX buffer just written. */
	tid = skb_copy_bits(skb, 0, eth, sizeof(eth)) ? 0 :
	      wcn_tx_tid(eth, skb->len);
	p[10] = tid;
	p[11] = s->lut;
	if (wcn_txba_frame(&s->txba, tid, jiffies, DP_TXBA_RETRY))
		*addba = true;
	s->tx_posts++;
	s->wdev.netdev->stats.tx_packets++;
	s->wdev.netdev->stats.tx_bytes += skb->len;
	return k;
drop:
	s->wdev.netdev->stats.tx_dropped++;
	return -1;
}

static unsigned long dp_queued_at(const struct sk_buff *skb)
{
	return *(const unsigned long *)skb->cb;
}

/* handle_tx_timeout: the oldest frame waited WCN_TX_STALE_MS: drop the
 * wcn_tx_stale_drop() oldest; the station stays.
 */
static void dp_stale_drop(struct station *s)
{
	unsigned long flags, at = 0;
	unsigned int queued, drop, i;
	struct sk_buff *skb;

	spin_lock_irqsave(&s->queue.lock, flags);
	skb = skb_peek(&s->queue);
	if (skb)
		at = dp_queued_at(skb);
	queued = skb_queue_len(&s->queue);
	spin_unlock_irqrestore(&s->queue.lock, flags);
	if (!skb || time_before(jiffies, at + msecs_to_jiffies(WCN_TX_STALE_MS)))
		return;
	drop = wcn_tx_stale_drop(queued);
	for (i = 0; i < drop && (skb = skb_dequeue(&s->queue)); i++) {
		s->wdev.netdev->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
	}
	s->tx_stale += i;
	if (i && s->tx_stale_logged++ < 8)
		dev_info(&s->control->pdev->dev,
			 "TX queue: %u of %u frames older than %u ms dropped; TX buffers out %u, pushes %u, push in flight %d\n",
			 i, queued, WCN_TX_STALE_MS, wcn_tx_out(&s->txp),
			 s->txp.pushes, s->txp.in_flight);
}

/* sprdwl_tx_eachmode_data, sprdwl_intf_tx_list: as many queued frames
 * as credit and push room allow go into one push of up to
 * WCN_PUSH_LISTS lists of 96 addresses; more pushes while there is room.
 */
static int dp_tx(struct station *s)
{
	bool addba = false;
	int ret = 0;

	while (!s->closing && skb_queue_len(&s->queue) &&
	       s->txp.pushes < WCN_PUSHES) {
		unsigned int room = min_t(unsigned int, WCN_PUSH_LISTS,
					  WCN_PUSH_LIST_SLOTS - s->txp.lists_used);
		unsigned int max = min(wcn_tx_credit(&s->txp),
				       room * WCN_PUSH_LIST_ADDRS);
		unsigned int n = 0, lists, k, l, i;
		struct sk_buff *skb;
		int first;

		if (!max)
			break;
		dp_stale_drop(s);
		while (n < max && (skb = skb_dequeue(&s->queue))) {
			int b = dp_tx_frame(s, skb, &addba);

			dev_consume_skb_any(skb);
			if (b >= 0)
				s->tx_batch[n++] = b;
		}
		if (!n)
			continue;
		lists = wcn_push_lists(n);
		first = wcn_push_add(&s->txp, lists, false, n);
		if (first < 0) {
			ret = fullmac_fail(s, -ENOSPC, "TX push without room");
			break;
		}
		for (k = 0, i = 0; k < lists; k++) {
			unsigned int count = min(n - i, (unsigned int)WCN_PUSH_LIST_ADDRS);
			u8 *list;

			l = (first + k) % WCN_PUSH_LIST_SLOTS;
			list = wcn_list(HIF(s), l);
			list[0] = 0x14 | CTX(s) << 5;
			list[1] = 7;
			list[2] = 0x80;
			put_unaligned_le16(count, list + 3);
			put_unaligned_le16(0, list + 5);
			for (unsigned int j = 0; j < count; j++, i++) {
				u64 a;

				wcn_packet(HIF(s), false, s->tx_batch[i], &a);
				put_unaligned_le32(a, list + 7 + 5 * j);
				list[7 + 5 * j + 4] = a >> 32;
			}
			s->list_len[l] = 7 + 5 * count;
		}
		if (dp_push_post(s)) {
			ret = -EIO;
			break;
		}
	}
	/* sprdwl_tx_addba queues the request as work: the worker sends it. */
	if (addba)
		mod_delayed_work(system_percpu_wq, &s->poll, 0);
	return ret;
}

/* One message of port 3 or 4. Events go to the worker (they report to
 * cfg80211, which may sleep); everything else is handled here.
 */
static int dp_message(struct station *s, int i, u8 *buf, unsigned int len)
{
	struct sk_buff *skb;

	if (len < 1 || len > WCN_RX_STRIDE)
		return fullmac_proto(s, "RX message length");
	fullmac_count_port(s, i - 2, buf, len);
	if ((buf[0] & 7) != 1)
		return fullmac_message(s, buf, len);
	skb = alloc_skb(len, GFP_ATOMIC);
	if (!skb || skb_queue_len(&s->dp_events) >= 16) {
		kfree_skb(skb);
		s->dp_events_dropped++;
		return 0;
	}
	skb_put_data(skb, buf, len);
	skb_queue_tail(&s->dp_events, skb);
	s->dp_events_deferred++;
	mod_delayed_work(system_percpu_wq, &s->poll, 0);
	return 0;
}

/* Ports 3 and 4: the finished messages (up to the budget of delivered
 * frames), then the same number of descriptors posted again, with one
 * RX request (sprdwl_free_rx_data).
 */
static int dp_rx_port(struct station *s, int i, unsigned int stop,
		      bool kicked, bool *more)
{
	int n = wcn_ring_ready(HIF(s), i), k, ret;
	unsigned int taken = 0, len, slot;
	u8 *buf;

	if (n < 0)
		return fullmac_fail(s, n, dp_where[i]);
	if (n && kicked && wcn_irq_count(HIF(s), i) == s->irq_seen[i])
		s->dp_no_irq[i]++;
	s->irq_seen[i] = wcn_irq_count(HIF(s), i);
	s->dp_ready_max[i - 3] = max_t(unsigned int, s->dp_ready_max[i - 3], n);
	for (k = 0; k < n; k++) {
		if ((int)(s->rx_delivered - stop) >= 0) {
			*more = true;
			break;
		}
		slot = wcn_ring_take(HIF(s), i, &len);
		taken++;
		buf = wcn_ring_buf(HIF(s), i, slot);
		/* One read of the uncached message; parsed from the copy
		 * (dp_message refuses a bad length).
		 */
		if (len >= 1 && len <= WCN_RX_STRIDE) {
			memcpy(s->rx_msg, buf, len);
			buf = s->rx_msg;
		}
		s->dp_rx_msgs++;
		ret = dp_message(s, i, buf, len);
		if (ret) {
			fullmac_fail(s, ret, dp_where[i]);
			return ret;
		}
	}
	if (taken) {
		ret = wcn_ring_rx_post(HIF(s), i, taken);
		if (ret)
			return fullmac_fail(s, ret, dp_where[i]);
	}
	return 0;
}

static void dp_reorder_timeouts(struct station *s)
{
	unsigned int tid;

	for (tid = 0; tid < WCN_RO_TIDS; tid++) {
		struct wcn_ro *ro = &s->ro[tid];

		if (!ro->armed || time_before(jiffies, ro->deadline))
			continue;
		if (ro->active && ro->buff_cnt)
			s->ro_timeouts++;
		if (wcn_ro_timeout(ro, &s->ro_ops, jiffies)) {
			s->ro_gave_up++;
			s->delba_req |= BIT(tid);
			mod_delayed_work(system_percpu_wq, &s->poll, 0);
		}
	}
}

int datapath_poll(struct napi_struct *napi, int budget)
{
	struct station *s = container_of(napi, struct station, napi);
	struct net_device *ndev = s->wdev.netdev;
	struct sk_buff_head out;
	struct sk_buff *skb;
	unsigned int start;
	bool more = false, kicked = READ_ONCE(s->kicked);
	int work = 0, ret = 0;
	u64 t0 = local_clock(), t1 = t0;

	__skb_queue_head_init(&out);
	WRITE_ONCE(s->kicked, false);
	spin_lock(&s->dp_lock);
	if (READ_ONCE(s->error))
		goto unlock;
	s->dp_polls++;
	s->dp_cpu_polls[min_t(unsigned int, raw_smp_processor_id(),
			      WCN_DP_CPUS - 1)]++;
	start = s->rx_delivered;
	ret = dp_tx_complete(s, kicked);
	/* Budget 0 (netpoll): TX completions only, no napi_complete. */
	if (!ret && budget) {
		t1 = local_clock();
		ret = dp_rx_port(s, 4, start + budget, kicked, &more);
		if (!ret)
			ret = dp_rx_port(s, 3, start + budget, kicked, &more);
		if (!ret)
			dp_reorder_timeouts(s);
		s->dp_rx_ns += local_clock() - t1;
		if (!ret)
			ret = datapath_refill(s);
	}
	if (!ret)
		ret = dp_tx(s);
	work = min_t(int, s->rx_delivered - start, budget);
	s->dp_rx_msdus += s->rx_delivered - start;
	skb_queue_splice_tail_init(&s->rx_out, &out);
	if (netif_queue_stopped(ndev) && wcn_txq_wake(skb_queue_len(&s->queue)))
		netif_wake_queue(ndev);
unlock:
	spin_unlock(&s->dp_lock);
	t1 = local_clock();
	while ((skb = __skb_dequeue(&out)))
		napi_gro_receive(napi, skb);
	s->dp_gro_ns += local_clock() - t1;
	s->dp_poll_ns += local_clock() - t0;
	if (!budget)
		return 0;
	if (more && !ret)
		return budget;
	napi_complete_done(napi, work);
	return work;
}

/* Frames for the stack collected outside NAPI (port 1, BA events). */
void datapath_flush_rx(struct station *s)
{
	struct sk_buff_head out;
	struct sk_buff *skb;

	__skb_queue_head_init(&out);
	spin_lock_bh(&s->dp_lock);
	skb_queue_splice_tail_init(&s->rx_out, &out);
	spin_unlock_bh(&s->dp_lock);
	while ((skb = __skb_dequeue(&out)))
		netif_rx(skb);
}

/* A unicast QoS MSDU of a TID with an active session goes into its
 * reorder buffer (reorder.c reorder_data_process), which then owns SKB;
 * false when it does not belong there.
 */
bool datapath_reorder(struct station *s, const struct wcn_rxd *r, int group,
		      struct sk_buff *skb)
{
	struct wcn_ro *ro;

	if (!wcn_daily || group || r->bcmc || !r->qos || r->tid >= WCN_RO_TIDS)
		return false;
	ro = &s->ro[r->tid];
	if (!ro->active)
		return false;
	if (wcn_ro_insert(ro, &s->ro_ops, r->seq, r->pn, r->last_msdu, skb,
			  jiffies)) {
		s->ro_late++;
		s->wdev.netdev->stats.rx_dropped++;
		if (s->ro_logged++ < 8)
			dev_info(&s->control->pdev->dev,
				 "RX reorder drop: tid %u seq %u window %u..%u held %u, amsdu %d first/last %d/%d\n",
				 r->tid, r->seq, ro->win_start, ro->win_limit,
				 ro->buff_cnt, r->amsdu, r->first_msdu, r->last_msdu);
	}
	return true;
}

/* Event 243 (cdba942 reorder.c wlan_ba_session_event), worker context.
 * ADDBA_REQ for this association's LUT: a session with the request's
 * window, answered with success 1 (0 when it cannot be made); DELBA,
 * BAR and filter events act on an active session.
 */
void datapath_ba_event(struct station *s, const struct wcn_ba_event *ev)
{
	struct wcn_ro *ro = ev->tid < WCN_RO_TIDS ? &s->ro[ev->tid] : NULL;
	int ret;

	spin_lock_bh(&s->dp_lock);
	switch (ev->type) {
	case WCN_BA_ADDBA_REQ:
		if (ev->lut != s->lut || !s->connected)
			break;
		ret = ro ? wcn_ro_start(ro, ev->win_start, ev->win_size,
					msecs_to_jiffies(DP_RO_PERIOD_MS)) :
			   -EINVAL;
		s->ba_rsp |= BIT(ev->tid);
		if (ret)
			s->ba_rsp_ok &= ~BIT(ev->tid);
		else
			s->ba_rsp_ok |= BIT(ev->tid);
		break;
	case WCN_BA_DELBA:
		if (ro)
			wcn_ro_stop(ro, &s->ro_ops);
		break;
	case WCN_BA_BAR:
		if (ro)
			wcn_ro_bar(ro, &s->ro_ops, ev->win_start, jiffies);
		break;
	case WCN_BA_FILTER:
		if (ro && ro->active)
			wcn_ro_insert(ro, &s->ro_ops, ev->win_start, 0, true,
				      NULL, jiffies);
		break;
	case WCN_BA_DELTXBA:
		/* reorder.c SPRDWL_DELTXBA_EVENT: the TX session of the TID
		 * ended; prepare_addba may ask again.
		 */
		if (s->lut && ev->lut == s->lut)
			wcn_txba_result(&s->txba, ev->tid, false);
		break;
	default:
		break;
	}
	spin_unlock_bh(&s->dp_lock);
	datapath_flush_rx(s);
}

/* A new association, the end of one, or an update or delete of the AP's
 * station entry (event 245): no session survives it (peer_entry_delba
 * frees what is held; DEL_LUT_INDEX clears the TX block-ack state).
 * Caller holds dp_lock.
 */
void datapath_link_reset(struct station *s)
{
	unsigned int tid;

	for (tid = 0; tid < WCN_RO_TIDS; tid++) {
		wcn_ro_flush(&s->ro[tid], &s->ro_ops);
		s->ro[tid].active = s->ro[tid].armed = false;
	}
	s->ba_rsp = s->ba_rsp_ok = s->delba_req = 0;
	memset(&s->txba, 0, sizeof(s->txba));
}

netdev_tx_t datapath_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct station *s = wiphy_priv(dev->ieee80211_ptr->wiphy);
	unsigned int n = min_t(unsigned int, skb->len, 96);
	u8 head[96];

	if (skb->len < ETH_HLEN || skb->len > ETH_FRAME_LEN ||
	    skb_copy_bits(skb, 0, head, n)) {
		dev->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	/* ARP, EAPOL and DHCP go by TX_DATA (command 72) from the worker. */
	if (fullmac_data2cmd(head, n)) {
		if (skb_queue_len(&s->cmd_queue) >= DP_CMD_QUEUE_MAX) {
			dev->stats.tx_dropped++;
			dev_kfree_skb_any(skb);
		} else {
			skb_queue_tail(&s->cmd_queue, skb);
			mod_delayed_work(system_percpu_wq, &s->poll, 0);
		}
		return NETDEV_TX_OK;
	}
	*(unsigned long *)skb->cb = jiffies;
	skb_queue_tail(&s->queue, skb);
	if (wcn_txq_stop(skb_queue_len(&s->queue))) {
		netif_stop_queue(dev);
		s->tx_stops++;
	}
	if (READ_ONCE(s->napi_on))
		napi_schedule(&s->napi);
	return NETDEV_TX_OK;
}

/* main.c sprdwl_tx_timeout (watchdog_timeo 2 s): abort a running scan
 * (the worker does it) and restart the queue; the station stays.
 */
void datapath_tx_timeout(struct net_device *dev, unsigned int txqueue)
{
	struct station *s = wiphy_priv(dev->ieee80211_ptr->wiphy);

	if (READ_ONCE(s->stopping) || READ_ONCE(s->closing))
		return;
	s->tx_timeouts++;
	dev_info_ratelimited(&s->control->pdev->dev,
			     "TX queue stopped for 2 s: %u queued, TX buffers out %u, pushes %u; restarted\n",
			     skb_queue_len(&s->queue), wcn_tx_out(&s->txp),
			     s->txp.pushes);
	WRITE_ONCE(s->tx_timeout_seen, true);
	netif_wake_queue(dev);
	mod_delayed_work(system_percpu_wq, &s->poll, 0);
	if (READ_ONCE(s->napi_on))
		napi_schedule(&s->napi);
}

/* After OPEN (cdba942 sprdwl_init_fw): the rings of ports 2 to 4, 100 RX
 * descriptors on ports 3 and 4, all SPRDWL_MAX_MH_BUF MH buffers in one
 * push of 5 lists. NAPI starts later (datapath_start); until then the
 * rings only fill.
 */
int datapath_open(struct station *s)
{
	struct wcn_transport *t = HIF(s);
	int i, ret;

	wcn_tx_pool_init(&s->txp);
	wcn_packet(t, true, 0, &s->rx_base0);
	wcn_packet(t, false, 0, &s->tx_base0);
	s->ro_ops = (struct wcn_ro_ops){ ro_link, ro_out, ro_drop, s };
	for (i = 2; i < 5; i++) {
		wcn_ring_start(t, i, dp_notify, s);
		s->irq_seen[i] = wcn_irq_count(t, i);
	}
	ret = wcn_ring_rx_post(t, 3, wcn_ring_room(t, 3)) ?:
	      wcn_ring_rx_post(t, 4, wcn_ring_room(t, 4));
	if (ret)
		return ret;
	for (i = 0; i < RX_SLOTS; i++)
		s->rx_pending[s->rx_npending++] = i;
	spin_lock_bh(&s->dp_lock);
	dp_mh_lists(s, RX_SLOTS / RX_BATCH);
	ret = dp_push_post(s);
	spin_unlock_bh(&s->dp_lock);
	return ret;
}

/* The vendor's RX threads (rx_msg_sc2355.c sprdwl_rx_work_queue and,
 * with SPLIT_STACK, sprdwl_rx_net_work_queue) run at nice -20 wherever
 * the scheduler puts them. Here NAPI gets its own thread (napi/wlan0-N),
 * at nice -20, on the cores the DT names arm,cortex-a75. Without a
 * thread, NAPI and the whole TCP receive run in softirq on CPU0, which
 * takes the PCIe MSI: an A55 that timed one busy loop 3.3 times slower
 * than CPU4 on a mainline kernel (2490 ms against 750 ms), and
 * the DT gives the scheduler no capacities to prefer the A75s by itself.
 */
static void dp_thread(struct station *s)
{
	struct device *dev = &s->control->pdev->dev;
	struct net_device *ndev = s->wdev.netdev;
	cpumask_var_t big;
	struct task_struct *t;
	int cpu, ret;

	ret = dev_set_threaded(ndev, NETDEV_NAPI_THREADED_ENABLED);
	t = READ_ONCE(s->napi.thread);
	if (ret || !t) {
		dev_info(dev, "NAPI thread: none (%d); NAPI runs in softirq\n", ret);
		return;
	}
	set_user_nice(t, -20);
	if (!zalloc_cpumask_var(&big, GFP_KERNEL))
		return;
	for_each_possible_cpu(cpu) {
		struct device_node *np = of_get_cpu_node(cpu, NULL);

		if (np && of_device_is_compatible(np, "arm,cortex-a75"))
			cpumask_set_cpu(cpu, big);
		of_node_put(np);
	}
	ret = cpumask_empty(big) ? -ENODEV : set_cpus_allowed_ptr(t, big);
	dev_info(dev, "NAPI thread %s, nice -20, CPUs %*pbl: %d\n", t->comm,
		 cpumask_pr_args(ret ? cpu_possible_mask : big), ret);
	free_cpumask_var(big);
}

void datapath_start(struct station *s)
{
	dp_thread(s);
	napi_enable(&s->napi);
	WRITE_ONCE(s->napi_on, true);
	local_bh_disable();
	napi_schedule(&s->napi);
	local_bh_enable();
}

/* cdba942 sprdwl_uninit_fw: no refill and no new TX from now on; wait up
 * to 100 x 2.5-3 ms while a push or TX buffers are out; RX runs all the
 * while (NAPI). The caller holds the station lock and drains port 1.
 */
void datapath_drain(struct station *s)
{
	unsigned int waits = 0;
	bool busy = false;

	spin_lock_bh(&s->dp_lock);
	s->closing = true;
	spin_unlock_bh(&s->dp_lock);
	while (waits < 100) {
		if (READ_ONCE(s->napi_on)) {
			local_bh_disable();
			napi_schedule(&s->napi);
			local_bh_enable();
		}
		spin_lock_bh(&s->dp_lock);
		busy = s->txp.pushes || wcn_tx_out(&s->txp);
		spin_unlock_bh(&s->dp_lock);
		if (!busy || READ_ONCE(s->error))
			break;
		waits++;
		usleep_range(2500, 3000);
	}
	dev_info(&s->control->pdev->dev,
		 "close drain: %u waits, TX buffers out %u, pushes %u, error %d\n",
		 waits, wcn_tx_out(&s->txp), s->txp.pushes, s->error);
}

/* NAPI off, the rings detached from this station (they stay posted: the
 * arena slot is never used again), held frames freed. Idempotent.
 */
void datapath_close(struct station *s)
{
	int i;

	if (READ_ONCE(s->napi_on)) {
		WRITE_ONCE(s->napi_on, false);
		napi_disable(&s->napi);
	}
	for (i = 2; i < 5; i++)
		wcn_ring_stop(HIF(s), i);
	spin_lock_bh(&s->dp_lock);
	datapath_link_reset(s);
	spin_unlock_bh(&s->dp_lock);
	skb_queue_purge(&s->rx_out);
	skb_queue_purge(&s->dp_events);
	skb_queue_purge(&s->cmd_queue);
}
