/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef JP_ADDR_LIST_H
#define JP_ADDR_LIST_H
#include <linux/types.h>
#include <linux/errno.h>
/* TX packet buffers in the WLAN arena slot. cdba942 allows
 * min(TXRX_TX_BUF_MAX_NUM 1024, max_fw_tx_dscr 1024) frames between the
 * address list and their TX return; the 4 MiB coherent arena (owners.h)
 * holds 400 here. Stage 5 without daily uses the first STAGE5_TX_SLOTS.
 */
#define TX_SLOTS 400
#define STAGE5_TX_SLOTS 8
/* cdba942 mm.h: SPRDWL_MAX_MH_BUF and SPRDWL_MAX_ADD_MH_BUF_ONCE. */
#define RX_SLOTS 500
#define RX_BATCH 100
/* Buffer strides in the arena: an MH RX buffer or RX message holds
 * SPRDWL_MAX_DATA_RXLEN 1676 bytes, which the vendor rounds to
 * SMP_CACHE_BYTES (sprdwl_rx_fill_mbuf: 1728); a TX buffer holds the
 * 16-byte header and an 802.3 frame of at most ETH_FRAME_LEN 1514.
 */
#define WCN_RX_STRIDE 1728
#define WCN_TX_STRIDE 1536
#define WCN_WORDS(n) (((n) + 63) / 64)
static inline int wcn_test(const __u64 *map, unsigned int k)
{
	return (map[k / 64] >> (k % 64)) & 1;
}
static inline void wcn_set(__u64 *map, unsigned int k)
{
	map[k / 64] |= 1ULL << (k % 64);
}
static inline void wcn_clear(__u64 *map, unsigned int k)
{
	map[k / 64] &= ~(1ULL << (k % 64));
}
/* cdba942 rx_msg_sc2355.h sprdwl_addr_trans_value types. */
#define WCN_RX_PROCESS 0
#define WCN_RX_FREE 1
#define WCN_RX_REQUEST 2
#define WCN_RX_FLUSH 3
struct wcn_returns {
	__u64 mask[WCN_WORDS(RX_SLOTS)];
	unsigned int nr, free, request, flush;
	unsigned short slot[RX_SLOTS];
};
/* The pool a return list names: slot k starts at BASE + k * STRIDE, and
 * only the POSTED slots may come back.
 */
struct wcn_pool {
	__u64 base;
	unsigned int stride, slots;
	const __u64 *posted;
};
/* Decode the entire list before changing ownership. Keep TLV order for RX.
 * TXC contains the Ethernet start (posted DMA base + 0x10); RX PROCESS
 * contains the posted base. Reject offsets, duplicate and non-posted IDs.
 * mm.c mm_single_event_process advances only the two-byte TLV header for
 * FREE, REQUEST and FLUSH; they carry no addresses. RX and TX are the
 * pools of the two directions (header bit 3).
 */
static inline int wcn_decode_returns(const unsigned char *p, unsigned int n,
				     const struct wcn_pool *rxp,
				     const struct wcn_pool *txp,
				     struct wcn_returns *out)
{
	const struct wcn_pool *pool;
	unsigned int rx, tlvs, count, k, w;
	if (!n || (p[0] & 7) != 4)
		return -EPROTO;
	rx = p[0] & 8;
	pool = rx ? rxp : txp;
	for (w = 0; w < WCN_WORDS(RX_SLOTS); w++)
		out->mask[w] = 0;
	out->nr = out->free = out->request = out->flush = 0;
	if (pool->slots > RX_SLOTS)
		return -EPROTO;
	if (rx) {
		if (n < 8)
			return -EPROTO;
		tlvs = p[7];
		p += 8;
		n -= 8;
		count = 0;
	} else {
		if (n < 7)
			return -EPROTO;
		tlvs = 1;
		count = p[3] | p[4] << 8;
		p += 7;
		n -= 7;
	}
	while (tlvs--) {
		if (rx) {
			if (n < 2)
				return -EPROTO;
			count = p[1];
			switch (p[0]) {
			case WCN_RX_PROCESS:
				break;
			case WCN_RX_FREE:
				out->free++;
				p += 2;
				n -= 2;
				continue;
			case WCN_RX_REQUEST:
				out->request++;
				p += 2;
				n -= 2;
				continue;
			case WCN_RX_FLUSH:
				out->flush++;
				p += 2;
				n -= 2;
				continue;
			default:
				return -EPROTO;
			}
			p += 2;
			n -= 2;
		}
		if (!count || count > pool->slots - out->nr || 5 * count > n)
			return -EPROTO;
		while (count--) {
			__u64 wire = (__u64)p[4] << 32 | (__u64)p[3] << 24 |
				     p[2] << 16 | p[1] << 8 | p[0];
			__u64 off = wire - (rx ? 0 : 16) - pool->base;

			if (wire < pool->base + (rx ? 0 : 16) ||
			    off % pool->stride ||
			    off / pool->stride >= pool->slots)
				return -EPROTO;
			k = off / pool->stride;
			if (!wcn_test(pool->posted, k) || wcn_test(out->mask, k))
				return -EPROTO;
			wcn_set(out->mask, k);
			out->slot[out->nr++] = k;
			p += 5;
			n -= 5;
		}
	}
	if (n)
		return -EPROTO;
	return (out->nr || out->free || out->request || out->flush) ? 0 :
								      -EPROTO;
}
#endif
