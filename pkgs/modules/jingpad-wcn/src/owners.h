/* SPDX-License-Identifier: GPL-2.0-only */
/* Client admission for the shared SC2355 eDMA engine. Bit 0 WLAN, bit 1 BT.
 * The caller serializes transitions. As in the vendor driver, the engine
 * starts once and pauses only at module removal: a client close never
 * pauses it, and a reopen relinks only that client's rings while it runs.
 * Each open uses a fresh arena slot, because firmware may remember posted
 * RX addresses, so each client can open WCN_OPENS times per load.
 */
#define WCN_OPENS 2
/* Arena slots. A WLAN open holds the stage-5 packet arena (500 MH RX
 * buffers, 2 x 101 RX messages, 400 TX buffers, transport.c struct
 * packet_arena); a BT open holds the command arena only (68 KiB). WLAN
 * opens 1 and 2 at 0 and 1.875 MiB, BT opens 1 and 2 at 3.75 and
 * 3.875 MiB of one 4 MiB arena (order 10, MAX_PAGE_ORDER on arm64 4K).
 */
#define WCN_WLAN_SLOT (15UL << 17)
#define WCN_BT_SLOT (1UL << 17)
#define WCN_SHARED_ARENA (WCN_OPENS * (WCN_WLAN_SLOT + WCN_BT_SLOT))
/* Offset of open n (1-based) of a client; bit 0 WLAN, bit 1 BT. */
static inline unsigned long owner_slot(unsigned int bit, unsigned int n)
{
	return bit == 2 ? WCN_OPENS * WCN_WLAN_SLOT + (n - 1) * WCN_BT_SLOT :
			  (n - 1) * WCN_WLAN_SLOT;
}
static inline unsigned long owner_slot_bytes(unsigned int bit)
{
	return bit == 2 ? WCN_BT_SLOT : WCN_WLAN_SLOT;
}
struct wcn_owners {
	unsigned int active, opens[2];
	bool started, failed;
};
/* Returns 1 for the first open of the load (install own rings while
 * paused, then start the engine), 0 for a later open (relink own rings in
 * the running engine), or -errno.
 */
static inline int owner_get(struct wcn_owners *o, unsigned int bit)
{
	unsigned int i = bit - 1;

	if (bit != 1 && bit != 2)
		return -EINVAL;
	if (o->failed)
		return -EIO;
	if (o->active & bit)
		return -EBUSY;
	if (o->opens[i] >= WCN_OPENS)
		return -ENOSPC;
	o->opens[i]++;
	o->active |= bit;
	if (o->started)
		return 0;
	o->started = true;
	return 1;
}
/* Returns 0 (stop only this client's channels; the engine keeps running)
 * or -EINVAL.
 */
static inline int owner_put(struct wcn_owners *o, unsigned int bit)
{
	if ((bit != 1 && bit != 2) || !(o->active & bit))
		return -EINVAL;
	o->active &= ~bit;
	return 0;
}
/* Only at module removal, with DMA paused, master off and links cleared. */
static inline void owner_drained(struct wcn_owners *o, bool proven)
{
	if (proven && !o->active)
		o->started = false;
	else
		o->failed = true;
}
