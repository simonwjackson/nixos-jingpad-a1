/* SPDX-License-Identifier: GPL-2.0-only */
/* Daily TX accounting without kernel state, shared by datapath.c and the
 * offline test tests/check-push.c: TX buffers between the address list
 * and their TX return (credit), the address lists and the pushes on
 * port 2 (channel 10), and the TX queue's flow control.
 *
 * cdba942 tx_msg_sc2355.c sprdwl_fc_test_send_num (PCIe): frames go to
 * the firmware while fewer than min(TXRX_TX_BUF_MAX_NUM, max_fw_tx_dscr)
 * are out (to_free_list); a TX return (sprdwl_tx_free_pcie_data) gives
 * the buffers back. if_sc2355.c sprdwl_intf_tx_list: one push carries
 * all frames that credit allows, PCIE_TX_NUM (96) addresses per list.
 * e81d25a4 edma_engine.c edma_push_link_async: port 2 has one push in
 * flight; up to max_pending - 1 = 3 more wait (pcie_hif_ops pending 4);
 * the TX complete interrupt pops the finished one and starts the next.
 */
#ifndef JP_TX_PUSH_H
#define JP_TX_PUSH_H
#include "addr-list.h"

#define WCN_PUSHES 4
#define WCN_PUSH_LISTS 5		/* DIV_ROUND_UP(TX_SLOTS, 96) */
#define WCN_PUSH_LIST_ADDRS 96		/* PCIE_TX_NUM */
#define WCN_PUSH_LIST_SLOTS 32		/* transport.h WCN_LISTS */
/* The last TX buffer carries command-path frames (TX_DATA, command 72);
 * it is never in a list.
 */
#define WCN_TX_CMD_SLOT (TX_SLOTS - 1)
#define WCN_TX_CREDIT (TX_SLOTS - 1)

struct wcn_push {
	unsigned char first, lists;
	_Bool mh;
	unsigned short frames;
	unsigned long posted_at;
};
struct wcn_tx_pool {
	/* TX buffers: a stack of free ones, and the ones out. */
	unsigned short free[WCN_TX_CREDIT];
	unsigned int nfree;
	__u64 busy[WCN_WORDS(RX_SLOTS)];
	/* Address lists: a ring of WCN_PUSH_LIST_SLOTS, used in push order. */
	unsigned int list_head, lists_used;
	/* Pushes: [head] is in flight when IN_FLIGHT; DONE of its lists are
	 * finished.
	 */
	struct wcn_push push[WCN_PUSHES];
	unsigned int push_head, pushes, done;
	_Bool in_flight;
};

static inline void wcn_tx_pool_init(struct wcn_tx_pool *p)
{
	unsigned int i;

	__builtin_memset(p, 0, sizeof(*p));
	for (i = 0; i < WCN_TX_CREDIT; i++)
		p->free[i] = WCN_TX_CREDIT - 1 - i;
	p->nfree = WCN_TX_CREDIT;
}
/* Frames that may go out now. */
static inline unsigned int wcn_tx_credit(const struct wcn_tx_pool *p)
{
	return p->nfree;
}
static inline unsigned int wcn_tx_out(const struct wcn_tx_pool *p)
{
	return WCN_TX_CREDIT - p->nfree;
}
/* A free TX buffer, now out; -1 when none. */
static inline int wcn_tx_get(struct wcn_tx_pool *p)
{
	unsigned int k;

	if (!p->nfree)
		return -1;
	k = p->free[--p->nfree];
	wcn_set(p->busy, k);
	return k;
}
/* A TX return (or an unsent buffer): -EPROTO for a buffer that is not
 * out.
 */
static inline int wcn_tx_put(struct wcn_tx_pool *p, unsigned int k)
{
	if (k >= WCN_TX_CREDIT || !wcn_test(p->busy, k))
		return -EPROTO;
	wcn_clear(p->busy, k);
	p->free[p->nfree++] = k;
	return 0;
}
/* The lists FRAMES addresses need. */
static inline unsigned int wcn_push_lists(unsigned int frames)
{
	return (frames + WCN_PUSH_LIST_ADDRS - 1) / WCN_PUSH_LIST_ADDRS;
}
/* Room for a push of LISTS lists: a push entry and the lists. */
static inline _Bool wcn_push_room(const struct wcn_tx_pool *p,
				  unsigned int lists)
{
	return lists && lists <= WCN_PUSH_LISTS && p->pushes < WCN_PUSHES &&
	       p->lists_used + lists <= WCN_PUSH_LIST_SLOTS;
}
/* Queue a push of LISTS lists; its first list index (the next LISTS - 1
 * follow modulo WCN_PUSH_LIST_SLOTS), or -1 without room.
 */
static inline int wcn_push_add(struct wcn_tx_pool *p, unsigned int lists,
			       _Bool mh, unsigned int frames)
{
	struct wcn_push *q;
	unsigned int first;

	if (!wcn_push_room(p, lists))
		return -1;
	first = (p->list_head + p->lists_used) % WCN_PUSH_LIST_SLOTS;
	q = &p->push[(p->push_head + p->pushes) % WCN_PUSHES];
	q->first = first;
	q->lists = lists;
	q->mh = mh;
	q->frames = frames;
	q->posted_at = 0;
	p->lists_used += lists;
	p->pushes++;
	return first;
}
/* List K of push Q. */
static inline unsigned int wcn_push_list(const struct wcn_push *q,
					 unsigned int k)
{
	return (q->first + k) % WCN_PUSH_LIST_SLOTS;
}
/* The push to post now (none in flight), marked in flight; NULL if none. */
static inline struct wcn_push *wcn_push_next(struct wcn_tx_pool *p,
					     unsigned long now)
{
	struct wcn_push *q;

	if (p->in_flight || !p->pushes)
		return 0;
	q = &p->push[p->push_head];
	q->posted_at = now;
	p->in_flight = 1;
	p->done = 0;
	return q;
}
/* The push in flight, or NULL. */
static inline struct wcn_push *wcn_push_current(struct wcn_tx_pool *p)
{
	return p->in_flight ? &p->push[p->push_head] : 0;
}
/* N more lists of the push in flight finished on port 2: 1 when that
 * push is done (its lists are free again), 0 when it is not yet,
 * -EPROTO for lists that were never posted.
 */
static inline int wcn_push_complete(struct wcn_tx_pool *p, unsigned int n)
{
	struct wcn_push *q = wcn_push_current(p);

	if (!n)
		return 0;
	if (!q || n > q->lists - p->done)
		return -EPROTO;
	p->done += n;
	if (p->done < q->lists)
		return 0;
	p->list_head = (p->list_head + q->lists) % WCN_PUSH_LIST_SLOTS;
	p->lists_used -= q->lists;
	p->push_head = (p->push_head + 1) % WCN_PUSHES;
	p->pushes--;
	p->in_flight = 0;
	p->done = 0;
	return 1;
}

/* The TX queue between ndo_start_xmit and the pushes. cdba942 stops the
 * netdev queue when its data message pool is used up (sprdwl_get_msg_buf,
 * SPRDWL_TX_QOS_POOL_SIZE) and wakes it 3 below (SPRDWL_TX_DATA_START_NUM);
 * the pool here is WCN_TXQ_CAP frames.
 */
#define WCN_TXQ_CAP 1024
#define WCN_TXQ_WAKE (WCN_TXQ_CAP - 3)
static inline _Bool wcn_txq_stop(unsigned int queued)
{
	return queued >= WCN_TXQ_CAP;
}
static inline _Bool wcn_txq_wake(unsigned int queued)
{
	return queued <= WCN_TXQ_WAKE;
}
/* handle_tx_timeout: when the oldest queued frame waited longer than
 * SPRDWL_TX_DATA_TIMEOUT (4 s), the QUEUED * QUEUED / pool size oldest
 * frames are dropped (all of them at most); the station stays.
 */
#define WCN_TX_STALE_MS 4000
static inline unsigned int wcn_tx_stale_drop(unsigned int queued)
{
	unsigned long long n = (unsigned long long)queued * queued / WCN_TXQ_CAP;

	return n > queued ? queued : (unsigned int)n;
}
#endif
