/* SPDX-License-Identifier: GPL-2.0-only */
/* Offline model of shared.inc client ordering. A return of 1 from
 * owner_get is the only place the engine starts; owner_drained at module
 * removal is the only place it pauses. Every other transition touches one
 * client's channels: no pause at a client close, and a reopen relinks
 * only its own rings in the running engine.
 */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include "../src/owners.h"

enum { WLAN = 1, BT = 2 };

struct engine {
	int starts, pauses, relinks;
	bool running;
};

static int open_client(struct wcn_owners *o, struct engine *e, unsigned int bit)
{
	int first = owner_get(o, bit);

	if (first == 1) {
		assert(!e->running && !e->starts);
		e->running = true;
		e->starts++;
	} else if (first == 0) {
		assert(e->running);
		e->relinks++;
	}
	return first;
}

static int close_client(struct wcn_owners *o, struct engine *e, unsigned int bit)
{
	bool was = e->running;
	int ret = owner_put(o, bit);

	/* A close never pauses: not for the peer, not for the last user. */
	assert(e->running == was);
	return ret;
}

/* Module removal: pause, master off, clear links. */
static void remove_module(struct wcn_owners *o, struct engine *e, bool proven)
{
	if (e->running) {
		e->running = false;
		e->pauses++;
	}
	owner_drained(o, proven);
}

/* One round: open first, then second, close in either order. */
static void round_trip(struct wcn_owners *o, struct engine *e,
		       unsigned int first, unsigned int close, unsigned int n)
{
	unsigned int second = first ^ (WLAN | BT);

	assert(close_client(o, e, first) == -EINVAL);
	assert(open_client(o, e, first) == (n == 1 ? 1 : 0));
	assert(open_client(o, e, first) == -EBUSY);
	assert(open_client(o, e, second) == 0);
	assert(o->opens[0] == n && o->opens[1] == n);
	assert(close_client(o, e, close) == 0);
	assert(o->active == (close ^ (WLAN | BT)));
	assert(close_client(o, e, close) == -EINVAL);
	assert(close_client(o, e, close ^ (WLAN | BT)) == 0);
	assert(!o->active && e->running && e->pauses == 0);
}

int main(void)
{
	unsigned int first, close;
	int cases = 0;

	/* The operator plan: round 2 reverses both orders of round 1. */
	for (first = WLAN; first <= BT; first++) {
		for (close = WLAN; close <= BT; close++) {
			struct wcn_owners o = { 0 };
			struct engine e = { 0 };

			round_trip(&o, &e, first, close, 1);
			round_trip(&o, &e, first ^ (WLAN | BT), close ^ (WLAN | BT), 2);
			assert(e.starts == 1 && e.relinks == 3 && e.pauses == 0);
			/* Each client's arena slots are used up. */
			assert(open_client(&o, &e, WLAN) == -ENOSPC);
			assert(open_client(&o, &e, BT) == -ENOSPC);
			assert(!o.active && e.running && !o.failed);
			remove_module(&o, &e, true);
			assert(e.pauses == 1 && !o.started && !o.failed);
			cases++;
		}
	}

	/* One client alone: close and reopen on the running engine. */
	for (first = WLAN; first <= BT; first++) {
		struct wcn_owners o = { 0 };
		struct engine e = { 0 };

		assert(open_client(&o, &e, first) == 1);
		assert(close_client(&o, &e, first) == 0);
		assert(open_client(&o, &e, first) == 0);
		assert(close_client(&o, &e, first) == 0);
		assert(open_client(&o, &e, first) == -ENOSPC);
		/* The peer's slots are its own. */
		assert(open_client(&o, &e, first ^ (WLAN | BT)) == 0);
		assert(e.starts == 1 && e.relinks == 2 && e.pauses == 0);
		cases++;
	}

	/* Reopen while the peer stays active. */
	{
		struct wcn_owners o = { 0 };
		struct engine e = { 0 };

		assert(open_client(&o, &e, BT) == 1);
		assert(open_client(&o, &e, WLAN) == 0);
		assert(close_client(&o, &e, WLAN) == 0);
		assert(open_client(&o, &e, WLAN) == 0);
		assert(o.active == (WLAN | BT) && o.opens[0] == 2 && o.opens[1] == 1);
		assert(e.starts == 1 && e.pauses == 0);
		cases++;
	}

	/* Only bits 0 and 1 are clients. */
	{
		struct wcn_owners o = { 0 };

		assert(owner_get(&o, 0) == -EINVAL);
		assert(owner_get(&o, WLAN | BT) == -EINVAL);
		assert(owner_get(&o, 4) == -EINVAL);
		assert(owner_put(&o, WLAN | BT) == -EINVAL);
		assert(!o.started && !o.active);
		cases++;
	}

	/* A client failure blocks new opens but not the peer's close. */
	{
		struct wcn_owners o = { 0 };

		assert(owner_get(&o, WLAN) == 1);
		assert(owner_get(&o, BT) == 0);
		o.failed = true; /* client_close saw a nonzero result */
		assert(owner_put(&o, WLAN) == 0);
		assert(owner_get(&o, WLAN) == -EIO);
		assert(owner_put(&o, BT) == 0);
		assert(owner_get(&o, BT) == -EIO);
		owner_drained(&o, true);
		assert(o.failed);
		cases++;
	}

	/* An uncertain drain at removal is sticky. */
	{
		struct wcn_owners o = { 0 };

		assert(owner_get(&o, WLAN) == 1);
		assert(owner_put(&o, WLAN) == 0);
		owner_drained(&o, false);
		assert(o.failed);
		assert(owner_get(&o, WLAN) == -EIO);
		cases++;
	}

	/* Drain with a client still active is never accepted. */
	{
		struct wcn_owners o = { 0 };

		assert(owner_get(&o, BT) == 1);
		owner_drained(&o, true);
		assert(o.failed && o.started);
		cases++;
	}

	/* Arena slots: every open in bounds, no two overlap, and a reopen's
	 * previous slot (the only links setup_channels keeps) sits one slot
	 * below it.
	 */
	{
		unsigned long at[2 * WCN_OPENS], len[2 * WCN_OPENS];
		unsigned int bit, n, i, j, k = 0;

		for (bit = WLAN; bit <= BT; bit++)
			for (n = 1; n <= WCN_OPENS; n++, k++) {
				at[k] = owner_slot(bit, n);
				len[k] = owner_slot_bytes(bit);
				assert(at[k] + len[k] <= WCN_SHARED_ARENA);
				if (n > 1)
					assert(owner_slot(bit, n - 1) == at[k] - len[k]);
			}
		for (i = 0; i < k; i++)
			for (j = i + 1; j < k; j++)
				assert(at[i] + len[i] <= at[j] || at[j] + len[j] <= at[i]);
		assert(WCN_SHARED_ARENA == 4UL << 20);
		cases++;
	}

	printf("check-owners: %d cases passed\n", cases);
	return 0;
}
