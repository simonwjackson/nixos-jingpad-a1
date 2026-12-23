/* SPDX-License-Identifier: GPL-2.0-only */
#include <linux/etherdevice.h>
#include <linux/netdevice.h>
#include <linux/unaligned.h>
#include <net/cfg80211.h>
#include "commands.h"
#include "addr-list.h"
#include "station-rx.h"
#include "tx-push.h"
#include "tx-ba.h"
struct station {
	struct wireless_dev wdev;
	struct ieee80211_supported_band band, band5;
	struct ieee80211_channel chan, wide[20];
	struct ieee80211_rate rates[4], rate5[3];
	struct completion start;
	struct control *control;
	int scan_result;
	bool scanned;
	char country[2];
	bool scan_enabled, fullmac, active, stopping, connecting, connected,
		used, ptk, gtk;
	struct mutex lock;
	struct delayed_work poll;
	struct sk_buff_head queue;
	bool local_disc, had_ptk, had_gtk;
	u64 pn[2][16];
	/* The bus address of MH RX slot 0 and TX buffer 0 (addr-list.h
	 * strides); TX buffers (tx-push.h), stage 5 uses STAGE5_TX_SLOTS.
	 */
	u64 rx_base0, tx_base0;
	struct wcn_tx_pool txp;
	DECLARE_BITMAP(info_seen, 256);
	/* MH RX pool (cdba942 mm.c): slots the firmware owns, and returned
	 * slots waiting for a full RX_BATCH address list. */
	__u64 rx_posted[WCN_WORDS(RX_SLOTS)];
	unsigned short rx_pending[RX_SLOTS];
	unsigned int rx_npending, rx_lists, rx_addrs, rx_free, rx_request,
		rx_flush;
	bool rx_filled;
	struct wcn_returns returns;
	/* Messages per RX port 7/9/11 by header type; [8] = RX return list. */
	unsigned int port_msgs[3][9];
	bool txc_sampled;
	unsigned int tx_posts;
	unsigned long tx_deadline[TX_SLOTS];
	u8 gtk_index, lut, peer[ETH_ALEN], bssid[ETH_ALEN];
	unsigned int tx_returns, rx_returns, eap_rx, eap_tx;
	unsigned int dhcp[3][6];
	/* BA events by type (0..6, 7 = other); stage 5: one pending ADDBA
	 * decline. Daily: ADDBA responses (bit per TID, success in ok),
	 * DELBA requests of sessions that gave up, the reorder sessions.
	 */
	unsigned int ba_events[8], ba_declined, ba_accepted;
	bool ba_pending;
	u8 ba_tid;
	u16 ba_rsp, ba_rsp_ok, delba_req;
	struct wcn_ro ro[WCN_RO_TIDS];
	struct wcn_ro_ops ro_ops;
	unsigned int ro_late, ro_timeouts, ro_gave_up, ro_logged;
	/* Daily TX block ack of the AP's entry (tx-ba.h, under dp_lock):
	 * requests sent (command 40), answered success or not, result lines
	 * written; event 245 bodies seen and ignored, lines written.
	 */
	struct wcn_txba txba;
	unsigned int addba_sent, addba_ok, addba_failed, addba_logged,
		lut_events, lut_ignored, lut_logged;
	/* Daily: one station context for the whole
	 * open. The channel of the current association; the pending scan
	 * (cdba942 priv->scan_request, done by event 130 or the 10 s timer);
	 * the country last sent with SET_REGDOM; installed key copies, so an
	 * identical reinstall keeps its receive PN; reorder.c reset_pn flags.
	 */
	struct ieee80211_channel *assoc_chan;
	struct cfg80211_scan_request *scan_req;
	unsigned long scan_deadline;
	char regdom[2];
	u8 ptk_key[16], gtk_key[4][16];
	u8 gtk_have;
	bool pn_reset[2][16];
	unsigned int scans, scans_aborted, scan_frames, scan_stray, assocs,
		link_ends, ptk_rekeys, gtk_rekeys, key_same, tx_stops;
	/* RX accounting: inline/MH arrivals, delivered, drops by reason. */
	unsigned int rx_inline, rx_mh, rx_delivered, rx_drop_state,
		rx_drop_cipher, rx_drop_pn, rx_drop_frag;
	/* Delivered unicast/group, inline type 2/3, ARP TX/RX, BA log. */
	unsigned int rx_cast[2], rx_type[2], arp_tx, arp_rx, ba_logged;
	/* Daily RX (station-rx.h): A-MSDU subframes seen and joined to their
	 * MPDU at the same PN, fragments seen and frames reassembled, the
	 * open MPDU and the reassembly nodes per key/TID.
	 */
	unsigned int rx_amsdu, rx_amsdu_joined, rx_frags, rx_defrag,
		rx_desc_logged, defrag_clock;
	struct wcn_amsdu amsdu[2][16];
	struct wcn_defrag defrag[WCN_DEFRAG_NODES];
	/* Replay drops: the last accepted seq_num per key/TID, drops by
	 * station-rx.h WCN_PN_* kind, drop lines written this open.
	 */
	unsigned short rx_seq[2][16];
	unsigned int rx_pn_kind[3], rx_pn_logged;
	/* Daily data path (datapath.c):
	 * NAPI owns ports 2 to 4 under dp_lock; process context takes it
	 * (spin_lock_bh) for the link, key and receive state NAPI reads.
	 * Frames for the command path (cmd_queue), events from the data
	 * ports for the worker (dp_events), frames ready for the stack
	 * (rx_out). closing: no refill, no new TX (sprdwl_uninit_fw).
	 */
	struct napi_struct napi;
	spinlock_t dp_lock;
	bool napi_on, closing, tx_timeout_seen, kicked;
	struct sk_buff_head cmd_queue, dp_events, rx_out;
	unsigned short list_len[WCN_LISTS];
	unsigned short tx_batch[WCN_PUSH_LISTS * WCN_PUSH_LIST_ADDRS];
	int irq_seen[5];
	/* Counters: NAPI polls; polls of the worker's 10 ms kick that found
	 * finished descriptors with no IRQ since the last poll (ports 2 to
	 * 4: a lost or late MSI); pushes done, their lists, pushes
	 * not finished after 200 ms and the longest; MH refills that had to
	 * wait for push room; TX frames dropped as stale (4 s), netdev
	 * watchdog timeouts (2 s); data-port events deferred or dropped;
	 * frames from the command queue; stale messages discarded at close.
	 */
	unsigned int dp_polls, dp_no_irq[5], pushes_done, push_lists,
		push_slow, push_longest_ms, mh_waits, tx_stale, tx_stale_logged,
		tx_timeouts, dp_events_deferred, dp_events_dropped, cmd_frames,
		close_discarded;
	bool push_slow_noted;
	/* RX path cost: polls per CPU; port 3/4 messages and
	 * the most found ready at once (of 100 posted); MSDUs delivered;
	 * ns in the RX ports, in GRO and in the whole poll. The cached copy
	 * of the message being parsed.
	 */
#define WCN_DP_CPUS 8
	unsigned int dp_cpu_polls[WCN_DP_CPUS], dp_ready_max[2], dp_rx_msgs;
	u64 dp_rx_msdus, dp_rx_ns, dp_gro_ns, dp_poll_ns;
	u8 rx_msg[WCN_RX_STRIDE] __aligned(64);
	/* For the failure line: the last command sent, the first check that
	 * refused a message; daily replies dropped as mismatched; replies
	 * and events with the resume bit (station-rx.h WCN_HDR_RESUME);
	 * daily events refused during a command wait and dropped.
	 */
	u8 cmd_id;
	const char *why;
	unsigned int reply_mismatch, resume_bit, wait_dropped;
	int error;
#ifdef WCN_SLEEP
	/* Daily-sleep build: the worker, NAPI and TX stopped for system sleep. */
	bool asleep;
#endif
};

extern const struct cfg80211_ops fullmac_ops;
extern const struct net_device_ops fullmac_netops;
int station_scan(struct wiphy *wiphy, struct cfg80211_scan_request *r);
void fullmac_init(struct station *s);
int fullmac_open(struct station *s);
int fullmac_stop(struct station *s);
/* Daily only: post the command RX port and start the worker after wlan0
 * exists; the scan callback; the SET_REGDOM rule for every registered
 * channel group (number of rules, or -errno).
 */
void fullmac_daily_start(struct station *s);
/* Daily: detach the data path from the transport before the station is
 * freed (idempotent).
 */
void fullmac_release(struct station *s);
int fullmac_daily_scan(struct station *s, struct cfg80211_scan_request *r);
int station_regdom_rule(struct station *s, u8 *rule, size_t size);
/* fullmac.c for datapath.c: the failure line, a refused message, the
 * per-port header count, one RX or address-list message (event bodies
 * excluded), one delivered frame, the command-path frame check, the PN
 * drop log, an event body (worker).
 */
int fullmac_fail(struct station *s, int err, const char *where);
int fullmac_proto(struct station *s, const char *why);
void fullmac_count_port(struct station *s, unsigned int port, const u8 *p,
			int n);
int fullmac_message(struct station *s, u8 *p, int n);
void fullmac_rx_out(struct station *s, struct sk_buff *skb, int group);
bool fullmac_data2cmd(const u8 *eth, size_t len);
void fullmac_note_pn_drop(struct station *s, const struct wcn_rxd *r,
			  int group, unsigned int tid, unsigned short seq,
			  u64 pn, u64 last_pn, unsigned int msdus, bool open);
/* datapath.c: the daily data path. */
int datapath_open(struct station *s);
void datapath_start(struct station *s);
void datapath_drain(struct station *s);
void datapath_close(struct station *s);
int datapath_poll(struct napi_struct *napi, int budget);
netdev_tx_t datapath_xmit(struct sk_buff *skb, struct net_device *dev);
void datapath_tx_timeout(struct net_device *dev, unsigned int txqueue);
int datapath_refill(struct station *s);
int datapath_tx_returns(struct station *s, const struct wcn_returns *r);
bool datapath_reorder(struct station *s, const struct wcn_rxd *r, int group,
		      struct sk_buff *skb);
void datapath_ba_event(struct station *s, const struct wcn_ba_event *ev);
void datapath_link_reset(struct station *s);
void datapath_flush_rx(struct station *s);
