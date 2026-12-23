/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include "../src/addr-list.h"
static struct wcn_returns r;
int main(void)
{
	__u64 both[WCN_WORDS(RX_SLOTS)] = { 3 }, first[WCN_WORDS(RX_SLOTS)] = { 1 };
	__u64 high[WCN_WORDS(RX_SLOTS)] = { 0 };
	/* Slot k at 0x8100001000 + k * 0x1000 in both pools. */
	struct wcn_pool rxp = { 0x8100001000ULL, 0x1000, RX_SLOTS, both };
	struct wcn_pool txp = { 0x8100001000ULL, 0x1000, TX_SLOTS, both };
	unsigned char tx[] = { 4, 99, 0,    2,	  0,	0, 0, 0x10, 0x20,
			       0, 0,  0x81, 0x10, 0x10, 0, 0, 0x81 };
	unsigned char rx[] = { 12,   0, 0, 0,	 0, 0, 0, 2,	0, 1, 0,
			       0x20, 0, 0, 0x81, 0, 1, 0, 0x10, 0, 0, 0x81 };
	/* REQUEST, then PROCESS of the last pool slot (0x81001f4000), then
	 * FLUSH.
	 */
	unsigned char mixed[] = { 12, 0, 0, 0, 0, 0, 0, 3, 2, 7,
				  0, 1, 0, 0x40, 0x1f, 0, 0x81, 3, 0 };
	unsigned char bad[] = { 12, 0, 0, 0, 0, 0, 0, 1, 4, 0 };
	/* TXC of the last TX slot: 0x8100001000 + 399 * 0x1000 + 16. */
	unsigned char last[] = { 4, 99, 0, 1, 0, 0, 0, 0x10, 0x00, 0x19, 0, 0x81 };
	__u64 txlast[WCN_WORDS(RX_SLOTS)] = { 0 };

	assert(!wcn_decode_returns(tx, sizeof(tx), &rxp, &txp, &r) &&
	       r.mask[0] == 3 && r.nr == 2);
	txp.posted = first;
	assert(wcn_decode_returns(tx, sizeof(tx), &rxp, &txp,
				  &r)); /* non-posted */
	txp.posted = both;
	tx[7] = 0;
	assert(wcn_decode_returns(tx, sizeof(tx), &rxp, &txp,
				  &r)); /* missing HW bias */
	tx[7] = 0x18;
	assert(wcn_decode_returns(tx, sizeof(tx), &rxp, &txp,
				  &r)); /* not a slot start */
	tx[7] = 16;
	tx[11] = 0x80;
	assert(wcn_decode_returns(tx, sizeof(tx), &rxp, &txp,
				  &r)); /* wrong bank: below the pool */
	assert(!wcn_decode_returns(rx, sizeof(rx), &rxp, &txp, &r) &&
	       r.slot[0] == 1 && r.slot[1] == 0 && !r.flush && !r.request);
	for (unsigned i = 0; i < sizeof(rx); i++)
		assert(wcn_decode_returns(rx, i, &rxp, &txp, &r));
	rx[18] = 0x20;
	assert(wcn_decode_returns(rx, sizeof(rx), &rxp, &txp,
				  &r)); /* duplicate across TLVs */
	wcn_set(high, RX_SLOTS - 1);
	rxp.posted = high;
	assert(!wcn_decode_returns(mixed, sizeof(mixed), &rxp, &txp, &r) &&
	       r.nr == 1 && r.slot[0] == RX_SLOTS - 1 && r.request == 1 &&
	       r.flush == 1 && wcn_test(r.mask, RX_SLOTS - 1));
	for (unsigned i = 0; i < sizeof(mixed); i++)
		assert(wcn_decode_returns(mixed, i, &rxp, &txp, &r));
	mixed[14] = 0x20;	/* slot 515: beyond the pool */
	assert(wcn_decode_returns(mixed, sizeof(mixed), &rxp, &txp, &r));
	assert(wcn_decode_returns(bad, sizeof(bad), &rxp, &txp,
				  &r)); /* unknown TLV type */
	wcn_set(txlast, TX_SLOTS - 1);
	txp.posted = txlast;
	assert(!wcn_decode_returns(last, sizeof(last), &rxp, &txp, &r) &&
	       r.nr == 1 && r.slot[0] == TX_SLOTS - 1);
	txp.slots = TX_SLOTS - 1;	/* the same address past a smaller pool */
	assert(wcn_decode_returns(last, sizeof(last), &rxp, &txp, &r));
	return 0;
}
