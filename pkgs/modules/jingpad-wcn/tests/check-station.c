/* SPDX-License-Identifier: GPL-2.0-only */
/* Offline cases for station-rx.h: the receive replay check across a
 * rekey (cdba942 reorder.c reset_pn), the BA event body, the scan-result
 * event body, the same-key comparison, the CONNECT parameter check, the
 * RSN capabilities in the CONNECT IEs, the SCAN SSID list, the RX
 * descriptor bits (rx_msdu_desc), A-MSDU subframes as the MAC hands them
 * up (one MH buffer each) and fragment reassembly, on synthetic buffers,
 * and the block-ack reorder buffer with the replay check after it; the
 * command-port header with the resume bit (the waits of commands.c and
 * fullmac.c).
 */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "../src/station-rx.h"

static void pn_cases(void)
{
	__u64 last = 0;
	_Bool reset = 0;

	/* First key: strictly increasing, replays and repeats dropped. */
	assert(wcn_rx_pn_accept(&last, &reset, 1) && last == 1);
	assert(wcn_rx_pn_accept(&last, &reset, 5) && last == 5);
	assert(!wcn_rx_pn_accept(&last, &reset, 5) && last == 5);
	assert(!wcn_rx_pn_accept(&last, &reset, 3) && last == 5);
	/* Rekey: a frame of the old key above the old PN still passes and
	 * keeps the reset pending; the new key's first frame (low PN)
	 * rebases; from then on strictly increasing again.
	 */
	reset = 1;
	assert(wcn_rx_pn_accept(&last, &reset, 6) && last == 6 && reset);
	assert(wcn_rx_pn_accept(&last, &reset, 1) && last == 1 && !reset);
	assert(!wcn_rx_pn_accept(&last, &reset, 1));
	assert(!wcn_rx_pn_accept(&last, &reset, 0));
	assert(wcn_rx_pn_accept(&last, &reset, 2) && last == 2);
	/* A rekey whose first frame equals the old PN rebases too (<=). */
	reset = 1;
	assert(wcn_rx_pn_accept(&last, &reset, 2) && !reset);
	assert(!wcn_rx_pn_accept(&last, &reset, 2));
	/* 48-bit PNs compare as numbers. */
	last = 0x0000ffffffffULL;
	reset = 0;
	assert(wcn_rx_pn_accept(&last, &reset, 0x000100000000ULL));
	assert(!wcn_rx_pn_accept(&last, &reset, 0x0000ffffffffULL));
}

/* fullmac.c note_pn_drop: the kind of a refused frame. The walk follows
 * deliver(): the last accepted seq_num moves only on an accepted frame.
 */
static void pn_drop_cases(void)
{
	static const struct { unsigned short seq; __u64 pn; _Bool amsdu, last;
			      int want; } walk[] = {
		{ 12, 102, 1, 0, 1 },	/* MPDU 12, first subframe */
		{ 12, 102, 1, 1, 2 },	/* joins it, ends it */
		{ 11, 101, 1, 0, 0 },	/* MPDU 11 after 12: older seq */
		{ 11, 101, 1, 1, 0 },	/* its second subframe: older seq */
		{ 12, 102, 1, 0, 0 },	/* MPDU 12 again: same PN */
		{ 13, 100, 0, 0, 0 },	/* newer seq, lower PN: other */
		{ 13, 103, 0, 0, 1 },
	};
	static const int kind[] = { -1, -1, WCN_PN_OLDER, WCN_PN_OLDER,
				    WCN_PN_SAME, WCN_PN_OTHER, -1 };
	struct wcn_amsdu a = { 0 };
	struct wcn_rxd r;
	__u64 last = 101;
	_Bool reset = 0;
	unsigned short last_seq = 11;

	assert(wcn_seq_behind(12, 12) == 0);
	assert(wcn_seq_behind(12, 11) == 1);
	assert(wcn_seq_behind(12, 13) == 4095);
	assert(wcn_seq_behind(0, 4095) == 1);		/* across the wrap */
	assert(wcn_seq_behind(4095, 0) == 4095);
	assert(wcn_seq_behind(2047, 0) == 2047);
	assert(wcn_seq_behind(2048, 0) == 2048);
	assert(wcn_rx_pn_drop_kind(5, 5, 7, 7) == WCN_PN_SAME);
	assert(wcn_rx_pn_drop_kind(5, 5, 7, 3) == WCN_PN_SAME);
	assert(wcn_rx_pn_drop_kind(5, 4, 7, 6) == WCN_PN_OLDER);
	assert(wcn_rx_pn_drop_kind(5, 4, 2047, 0) == WCN_PN_OLDER);
	assert(wcn_rx_pn_drop_kind(5, 4, 2048, 0) == WCN_PN_OTHER);
	assert(wcn_rx_pn_drop_kind(5, 4, 7, 7) == WCN_PN_OTHER);
	assert(wcn_rx_pn_drop_kind(5, 4, 7, 8) == WCN_PN_OTHER);
	assert(wcn_rx_pn_drop_kind(5, 4, 0, 4095) == WCN_PN_OLDER);
	assert(!strcmp(wcn_rx_pn_drop_name(WCN_PN_SAME), "same PN"));
	assert(!strcmp(wcn_rx_pn_drop_name(WCN_PN_OLDER), "older seq"));
	for (unsigned int i = 0; i < sizeof(walk) / sizeof(walk[0]); i++) {
		__u64 before = last;
		int ret;

		memset(&r, 0, sizeof(r));
		r.seq = walk[i].seq;
		r.pn = walk[i].pn;
		r.amsdu = walk[i].amsdu;
		r.last_msdu = walk[i].last;
		ret = wcn_rx_msdu_accept(&last, &reset, &a, &r);
		assert(ret == walk[i].want);
		if (ret)
			last_seq = r.seq;
		else
			assert(wcn_rx_pn_drop_kind(before, r.pn, last_seq,
						   r.seq) == kind[i]);
	}
}

static void ba_cases(void)
{
	unsigned char req[8] = { 0, 7, 9, 0, 0x2c, 0x01, 64, 0 };
	struct wcn_ba_event ev;

	assert(!wcn_ba_parse(req, 8, &ev) && ev.type == WCN_BA_ADDBA_REQ &&
	       ev.tid == 7 && ev.lut == 9 && ev.win_start == 300 &&
	       ev.win_size == 64);
	req[0] = WCN_BA_BAR;
	req[4] = 0xff;
	req[5] = 0x0f;
	assert(!wcn_ba_parse(req, 8, &ev) && ev.type == WCN_BA_BAR &&
	       ev.win_start == 4095);
	req[1] = 16;					/* TID out of range */
	assert(wcn_ba_parse(req, 8, &ev) == -EPROTO);
	req[1] = 7;
	for (unsigned int n = 0; n < 12; n++)
		if (n != 8)
			assert(wcn_ba_parse(req, n, &ev) == -EPROTO);
}

static void scan_cases(void)
{
	unsigned char ev[12 + 40] = { 4, 149, (unsigned char)-50, 0,
				      1, 2, 3, 4, 5, 6, 40, 0, 0x80, 0 };
	unsigned int len = 0;

	assert(wcn_scan_bss(ev, sizeof(ev), &len) == 0 && len == 40);
	ev[12] = 0x50;					/* probe response */
	assert(wcn_scan_bss(ev, sizeof(ev), &len) == 0);
	ev[12] = 0x40;					/* probe request */
	assert(wcn_scan_bss(ev, sizeof(ev), &len) == -EPROTO);
	ev[12] = 0x88;					/* QoS data */
	assert(wcn_scan_bss(ev, sizeof(ev), &len) == -EPROTO);
	ev[12] = 0x80;
	for (unsigned int n = 0; n < sizeof(ev); n++)
		assert(wcn_scan_bss(ev, n, &len) == -EPROTO);
	ev[10] = 35;					/* shorter than a beacon */
	assert(wcn_scan_bss(ev, 12 + 35, &len) == -EPROTO);
	ev[10] = 40;
	ev[0] = 1;					/* another frame type */
	assert(wcn_scan_bss(ev, sizeof(ev), &len) == 1);
}

static void key_cases(void)
{
	unsigned char a[16], b[16];

	memset(a, 0x5a, sizeof(a));
	memcpy(b, a, sizeof(b));
	assert(wcn_key_equal(a, b));
	for (int i = 0; i < 16; i++) {
		b[i] ^= 1;
		assert(!wcn_key_equal(a, b));
		b[i] ^= 1;
	}
}

/* What wpa_supplicant 2.11 (nl80211, driver SME) sends for an NM wpa-psk
 * profile with PMF optional to a PSK-only CCMP AP: the selected AKM PSK
 * first, the profile's PSK-SHA256 after it (wpas_update_allowed_key_mgmt),
 * no USE_MFP (no MFP_OPTIONAL feature), open authentication, the RSN
 * element with MFPC in the IEs, the BSSID and the frequency.
 */
static const struct wcn_connect_req nm_default = {
	.wpa_versions = WCN_WPA_VERSION_2, .n_akm = 2, .akm0 = WCN_AKM_PSK,
	.n_pairwise = 1, .pairwise0 = WCN_SUITE_CCMP, .group = WCN_SUITE_CCMP,
	.mfp = WCN_MFP_NO, .auth_type = WCN_AUTH_OPEN, .ssid_len = 8,
	.ie_len = 40,
};

static void connect_cases(void)
{
	struct wcn_connect_req c = nm_default;

	assert(!wcn_connect_refusal(&c, 1));
	/* Stage 5 keeps exactly one AKM. */
	assert(!strcmp(wcn_connect_refusal(&c, 0), "AKM count"));
	c.n_akm = 1;				/* the stage-5 hand config */
	assert(!wcn_connect_refusal(&c, 0) && !wcn_connect_refusal(&c, 1));
	c.auth_type = WCN_AUTH_AUTOMATIC;
	assert(!wcn_connect_refusal(&c, 1));
	c.auth_type = 1;			/* shared key */
	assert(!strcmp(wcn_connect_refusal(&c, 1), "auth type"));
	c = nm_default;
	c.n_akm = 0;
	c.akm0 = 0;
	assert(!strcmp(wcn_connect_refusal(&c, 1), "AKM count"));
	/* The supplicant selected PSK-SHA256 (or SAE): its RSN element and
	 * handshake follow that AKM, so PSK later in the list is no use.
	 */
	c = nm_default;
	c.akm0 = 0x000fac06;
	assert(!strcmp(wcn_connect_refusal(&c, 1), "selected AKM not PSK"));
	c.akm0 = 0x000fac08;
	assert(!strcmp(wcn_connect_refusal(&c, 1), "selected AKM not PSK"));
	c = nm_default;
	c.wpa_versions = 4;			/* WPA3 (SAE) */
	assert(!strcmp(wcn_connect_refusal(&c, 1), "WPA version not 2"));
	c = nm_default;
	c.mfp = 1;				/* NL80211_MFP_REQUIRED */
	assert(!strcmp(wcn_connect_refusal(&c, 1), "MFP not NO"));
	c = nm_default;
	c.n_pairwise = 2;
	assert(!strcmp(wcn_connect_refusal(&c, 1),
		       "pairwise cipher not one CCMP"));
	c = nm_default;
	c.group = 0x000fac02;			/* TKIP */
	assert(!strcmp(wcn_connect_refusal(&c, 1), "group cipher not CCMP"));
	c = nm_default;
	c.key_len = 5;
	assert(!strcmp(wcn_connect_refusal(&c, 1), "static key"));
	c = nm_default;
	c.ssid_len = 33;
	assert(!strcmp(wcn_connect_refusal(&c, 1), "SSID length"));
	c.ssid_len = 0;
	assert(!strcmp(wcn_connect_refusal(&c, 1), "SSID length"));
	c = nm_default;
	c.ie_len = 513;
	assert(!strcmp(wcn_connect_refusal(&c, 1), "IE length"));
	c.ie_len = 512;
	assert(!wcn_connect_refusal(&c, 1));
	c.bssid_invalid = 1;
	assert(!strcmp(wcn_connect_refusal(&c, 1), "BSSID not valid"));
	c = nm_default;
	c.over_nl80211 = 1;
	assert(!strcmp(wcn_connect_refusal(&c, 1), "control port over nl80211"));
}

static void rsn_cases(void)
{
	/* Extended capabilities, then RSN: version 1, group CCMP, one
	 * pairwise CCMP, two AKMs PSK and PSK-SHA256, capabilities 0x0080
	 * (MFPC, the supplicant's PMF optional).
	 */
	unsigned char ie[] = {
		127, 2, 0, 0,
		48, 24, 1, 0, 0x00, 0x0f, 0xac, 4,
		1, 0, 0x00, 0x0f, 0xac, 4,
		2, 0, 0x00, 0x0f, 0xac, 2, 0x00, 0x0f, 0xac, 6,
		0x80, 0x00,
	};

	assert(wcn_rsn_capab(ie, sizeof(ie)) == 0x80);
	ie[28] = 0x0c;				/* the a test run AP's 0x000c */
	assert(wcn_rsn_capab(ie, sizeof(ie)) == 0x0c);
	/* No capabilities field, a truncated element, no RSN element. */
	ie[5] = 22;
	assert(wcn_rsn_capab(ie, sizeof(ie) - 2) == -1);
	ie[5] = 23;				/* one byte of the field */
	assert(wcn_rsn_capab(ie, sizeof(ie) - 1) == -1);
	ie[5] = 24;
	for (unsigned int n = 0; n < sizeof(ie); n++)
		assert(wcn_rsn_capab(ie, n) == -1);
	assert(wcn_rsn_capab(ie, 4) == -1);
	ie[18] = 9;				/* AKM count past the end */
	assert(wcn_rsn_capab(ie, sizeof(ie)) == -1);
}

static void ssid_cases(void)
{
	struct wcn_ssid ssids[11] = {
		{ "home", 4 }, { "", 0 }, { "cafe-5g", 7 },
	};
	unsigned char out[9 * 33];

	/* A wildcard-only request (NM's own scans) gives no list: the same
	 * SCAN body as before directed scans.
	 */
	assert(wcn_scan_ssid_list(out, sizeof(out), ssids + 1, 1) == 0);
	/* wpa_supplicant's directed scan: one SSID, no wildcard. */
	assert(wcn_scan_ssid_list(out, sizeof(out), ssids, 1) == 5);
	assert(out[0] == 4 && !memcmp(out + 1, "home", 4));
	/* Directed plus wildcard: the wildcard is left out. */
	assert(wcn_scan_ssid_list(out, sizeof(out), ssids, 3) == 13);
	assert(out[5] == 7 && !memcmp(out + 6, "cafe-5g", 7));
	/* At most nine SSIDs, as the vendor; each up to 32 bytes. */
	for (unsigned int i = 0; i < 11; i++) {
		memset(ssids[i].ssid, 'a' + i, 32);
		ssids[i].ssid_len = 32;
	}
	assert(wcn_scan_ssid_list(out, sizeof(out), ssids, 11) == 9 * 33);
	assert(out[8 * 33] == 32 && out[8 * 33 + 1] == 'a' + 8);
	assert(wcn_scan_ssid_list(out, 9 * 33 - 1, ssids, 9) == -E2BIG);
	ssids[0].ssid_len = 33;
	assert(wcn_scan_ssid_list(out, sizeof(out), ssids, 1) == -EINVAL);
}

/* One synthetic MH buffer as the firmware returns it: rx_mh_desc (28
 * bytes, unused here), rx_msdu_desc (28 bytes), the 802.3 frame at
 * msdu_offset, then bytes the station must not deliver.
 */
struct mpdu_part {
	unsigned int seq, tid, frag, index, cipher;
	__u64 pn;
	_Bool amsdu, first, last, more, snap;
	const unsigned char *eth;
	unsigned int len;
};
static void put32(unsigned char *p, unsigned int v)
{
	p[0] = v;
	p[1] = v >> 8;
	p[2] = v >> 16;
	p[3] = v >> 24;
}
static unsigned int make_mh(unsigned char *buf, unsigned int size,
			    const struct mpdu_part *f)
{
	unsigned char *d = buf + WCN_RXD_SIZE;
	unsigned int bits = f->first << 4 | f->last << 5;

	assert(2 * WCN_RXD_SIZE + f->len + 8 <= size);
	memset(buf, 0xee, size);
	memset(buf, 0, 2 * WCN_RXD_SIZE);
	d[0] = 1 << 4 | 3;		/* ctx_id 1, host_type 3 */
	d[1] = 2 * WCN_RXD_SIZE;
	d[2] = f->len;
	d[3] = f->len >> 8;
	d[9] = f->index;
	d[10] = bits;
	d[11] = bits >> 8;
	put32(d + 12, f->snap << 8 | f->amsdu << 12 | 1u << 13 | f->tid << 16 |
		      f->seq << 20);
	put32(d + 16, (unsigned int)f->pn);
	put32(d + 20, (unsigned int)(f->pn >> 32 & 0xffff) | f->frag << 16 |
		      f->more << 20 | f->cipher << 24 | 1u << 31);
	memcpy(buf + 2 * WCN_RXD_SIZE, f->eth, f->len);
	return 2 * WCN_RXD_SIZE + f->len + 8;	/* 8 bytes after the frame */
}

static void rxd_cases(void)
{
	unsigned char d[WCN_RXD_SIZE] = { 0 };
	struct wcn_rxd r, z;
	static const struct {
		unsigned int byte, bit;
		size_t field;	/* offsetof the _Bool in struct wcn_rxd */
	} flag[] = {
		{ 10, 4, offsetof(struct wcn_rxd, first_msdu) },
		{ 10, 5, offsetof(struct wcn_rxd, last_msdu) },
		{ 13, 0, offsetof(struct wcn_rxd, snap) },	/* word 10 bit 8 */
		{ 13, 3, offsetof(struct wcn_rxd, ampdu) },	/* bit 11 */
		{ 13, 4, offsetof(struct wcn_rxd, amsdu) },	/* bit 12 */
		{ 12, 4, offsetof(struct wcn_rxd, bcmc) },	/* bit 4 */
		{ 13, 5, offsetof(struct wcn_rxd, qos) },	/* bit 13 */
		{ 22, 4, offsetof(struct wcn_rxd, more_frag) },	/* word 12 bit 20 */
		{ 23, 7, offsetof(struct wcn_rxd, done) },	/* bit 31 */
	};

	memset(&z, 0, sizeof(z));
	wcn_rxd_decode(d, &z);
	assert(!z.amsdu && !z.frag && !z.more_frag && !z.pn && !z.seq);
	/* Each flag sits on exactly one bit and moves exactly one field. */
	for (unsigned int i = 0; i < sizeof(flag) / sizeof(flag[0]); i++) {
		memset(d, 0, sizeof(d));
		d[flag[i].byte] = 1 << flag[i].bit;
		memset(&r, 0, sizeof(r));
		wcn_rxd_decode(d, &r);
		assert(*(_Bool *)((char *)&r + flag[i].field));
		*(_Bool *)((char *)&r + flag[i].field) = 0;
		assert(!memcmp(&r, &z, sizeof(r)));
	}
	/* The multi-bit fields, at their highest values. */
	memset(d, 0, sizeof(d));
	d[0] = 0xf3;
	d[1] = 0xab;
	d[2] = 0x34;
	d[3] = 0x12;
	d[9] = 7;
	put32(d + 12, 0xfffu << 20 | 0xfu << 16);
	put32(d + 16, 0x89abcdef);
	put32(d + 20, 0xfu << 24 | 0xfu << 16 | 0x4567);
	wcn_rxd_decode(d, &r);
	assert(r.ctx == 15 && r.offset == 0xab && r.len == 0x1234 &&
	       r.index == 7 && r.tid == 15 && r.seq == 0xfff && r.frag == 15 &&
	       r.cipher == 15 && r.pn == 0x456789abcdefULL);
	assert(!r.amsdu && !r.more_frag && !r.done && !r.snap);
	/* The bounds: frame after both descriptors, inside the buffer, at
	 * least an Ethernet header (two addresses for a later fragment).
	 */
	memset(&r, 0, sizeof(r));
	r.offset = 56;
	r.len = 14;
	assert(!wcn_rxd_bounds(&r, 70, 1));
	assert(wcn_rxd_bounds(&r, 69, 1) == -EPROTO);
	r.offset = 55;
	assert(wcn_rxd_bounds(&r, 1676, 1) == -EPROTO);
	r.offset = 28;
	assert(!wcn_rxd_bounds(&r, 42, 0));
	r.len = 13;
	assert(wcn_rxd_bounds(&r, 1676, 0) == -EPROTO);
	r.len = 12;
	r.frag = 1;
	assert(!wcn_rxd_bounds(&r, 1676, 0));
	r.len = 11;
	assert(wcn_rxd_bounds(&r, 1676, 0) == -EPROTO);
	r.offset = 200;
	r.len = 20;
	assert(wcn_rxd_bounds(&r, 199, 1) == -EPROTO);
}

/* The daily receive order of fullmac.c deliver() for one returned
 * buffer: decode, bounds, then reassembly or the per-MSDU replay check.
 * Delivered frames are appended to OUT (lengths in OUT_LEN).
 */
struct rx_model {
	__u64 pn[2][16];
	_Bool reset[2][16];
	struct wcn_amsdu amsdu[2][16];
	struct wcn_defrag defrag[WCN_DEFRAG_NODES];
	unsigned int clock, n, joined, replays, frag_drops;
	unsigned char out[8][WCN_DEFRAG_MAX];
	unsigned int out_len[8];
};
static int rx_one(struct rx_model *m, const unsigned char *buf,
		  unsigned int size)
{
	struct wcn_defrag *whole = 0;
	struct wcn_rxd r;
	const unsigned char *eth;
	int group, ret;

	wcn_rxd_decode(buf + WCN_RXD_SIZE, &r);
	if (r.ctx != 1 || !r.done || wcn_rxd_bounds(&r, size, 1))
		return -EPROTO;
	eth = buf + r.offset;
	group = eth[0] & 1;
	if (r.frag || r.more_frag) {
		m->amsdu[group][r.tid].open = 0;
		ret = wcn_defrag_add(m->defrag, &m->clock, group, &r, eth,
				     &m->pn[group][r.tid],
				     &m->reset[group][r.tid], &whole);
		if (ret == WCN_FRAG_REPLAY)
			m->replays++;
		if (ret == WCN_FRAG_DROP)
			m->frag_drops++;
		if (ret != WCN_FRAG_DONE)
			return ret;
		eth = whole->buf;
		r.len = whole->len;
	} else {
		ret = wcn_rx_msdu_accept(&m->pn[group][r.tid],
					 &m->reset[group][r.tid],
					 &m->amsdu[group][r.tid], &r);
		if (!ret) {
			m->replays++;
			return 0;
		}
		m->joined += ret == 2;
	}
	assert(m->n < 8);
	memcpy(m->out[m->n], eth, r.len);
	m->out_len[m->n++] = r.len;
	return 1;
}

/* An Ethernet frame: DA, SA (the AP), type IPv4, then FILL bytes. */
static unsigned int eth_frame(unsigned char *f, unsigned char da0,
			      unsigned int payload, unsigned char fill)
{
	static const unsigned char sa[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };

	memset(f, 0, 14);
	f[0] = da0;
	f[5] = 0x01;
	memcpy(f + 6, sa, 6);
	f[12] = 0x08;
	memset(f + 14, fill, payload);
	return 14 + payload;
}

static void amsdu_cases(void)
{
	static struct rx_model m;
	unsigned char e[3][1600], buf[3][1676], one[1676];
	unsigned int len[3], size[3];
	struct mpdu_part part = { .seq = 10, .tid = 0, .pn = 100,
				  .amsdu = 1, .snap = 1, .cipher = 2 };

	/* One A-MSDU of three TCP segments (1448, 1448 and 400 bytes after
	 * the IP header area), as the MAC hands it up: one buffer per
	 * subframe, each an 802.3 frame, same seq_num and PN, the last one
	 * marked last_msdu_of_mpdu.
	 */
	memset(&m, 0, sizeof(m));
	for (unsigned int i = 0; i < 3; i++) {
		len[i] = eth_frame(e[i], 0x02, i < 2 ? 1500 : 452, 0xa0 + i);
		part.eth = e[i];
		part.len = len[i];
		part.index = i;
		part.first = i == 0;
		part.last = i == 2;
		size[i] = make_mh(buf[i], sizeof(buf[i]), &part);
	}
	for (unsigned int i = 0; i < 3; i++)
		assert(rx_one(&m, buf[i], size[i]) == 1);
	/* Each subframe delivered whole, in order, without the bytes after
	 * msdu_len; two joined the MPDU of the first at the same PN.
	 */
	assert(m.n == 3 && m.joined == 2 && m.pn[0][0] == 100);
	for (unsigned int i = 0; i < 3; i++)
		assert(m.out_len[i] == len[i] && !memcmp(m.out[i], e[i], len[i]));
	assert(!m.amsdu[0][0].open);
	/* The same A-MSDU again (a replay): every subframe dropped. */
	for (unsigned int i = 0; i < 3; i++)
		assert(rx_one(&m, buf[i], size[i]) == 0);
	assert(m.n == 3 && m.replays == 3);
	/* The next A-MSDU (PN 101), its second subframe replayed while it is
	 * open: passes, as the vendor joins a same-seq same-PN MSDU of an
	 * MPDU that has not ended. After its last subframe, nothing more.
	 */
	m.n = 0;
	part.seq = 11;
	part.pn = 101;
	for (unsigned int i = 0; i < 3; i++) {
		part.eth = e[i];
		part.len = len[i];
		part.first = i == 0;
		part.last = i == 2;
		size[i] = make_mh(buf[i], sizeof(buf[i]), &part);
	}
	assert(rx_one(&m, buf[0], size[0]) == 1);
	assert(rx_one(&m, buf[1], size[1]) == 1);
	assert(rx_one(&m, buf[1], size[1]) == 1);
	assert(rx_one(&m, buf[2], size[2]) == 1);
	assert(rx_one(&m, buf[1], size[1]) == 0);
	assert(m.n == 4 && m.pn[0][0] == 101);
	/* A later subframe whose MPDU's first never arrived: no open MPDU,
	 * and its PN is not above the last one: dropped. One with a higher
	 * PN starts a new MPDU (the vendor delivers it too).
	 */
	m.n = 0;
	part.seq = 12;
	part.pn = 101;
	part.first = 0;
	part.last = 0;
	part.eth = e[1];
	part.len = len[1];
	size[1] = make_mh(buf[1], sizeof(buf[1]), &part);
	assert(rx_one(&m, buf[1], size[1]) == 0);
	part.pn = 102;
	size[1] = make_mh(buf[1], sizeof(buf[1]), &part);
	assert(rx_one(&m, buf[1], size[1]) == 1 && m.amsdu[0][0].open);
	/* A plain frame closes the open MPDU: its next subframe (same seq
	 * and PN 102, below the plain frame's 103) is a replay now.
	 */
	{
		struct mpdu_part plain = { .seq = 13, .pn = 103, .cipher = 2,
					   .snap = 1, .eth = e[0],
					   .len = len[0] };

		size[0] = make_mh(one, sizeof(one), &plain);
		assert(rx_one(&m, one, size[0]) == 1 && !m.amsdu[0][0].open);
	}
	assert(rx_one(&m, buf[1], size[1]) == 0);
	/* Another TID keeps its own PN and open MPDU. */
	part.tid = 5;
	part.seq = 1;
	part.pn = 7;
	part.first = 1;
	size[1] = make_mh(buf[1], sizeof(buf[1]), &part);
	assert(rx_one(&m, buf[1], size[1]) == 1 && m.pn[0][5] == 7 &&
	       m.pn[0][0] == 103 && m.amsdu[0][5].open);
	/* Same seq, other PN while open: not a subframe of that MPDU; the
	 * replay check decides (PN 6 < 7: dropped, and the MPDU is closed).
	 */
	part.first = 0;
	part.pn = 6;
	size[1] = make_mh(buf[1], sizeof(buf[1]), &part);
	assert(rx_one(&m, buf[1], size[1]) == 0 && !m.amsdu[0][5].open);
	/* Same PN, other seq_num while open: not that MPDU either. */
	part.first = 1;
	part.pn = 9;
	part.seq = 4;
	size[1] = make_mh(buf[1], sizeof(buf[1]), &part);
	assert(rx_one(&m, buf[1], size[1]) == 1 && m.amsdu[0][5].open);
	part.first = 0;
	part.seq = 5;
	size[1] = make_mh(buf[1], sizeof(buf[1]), &part);
	assert(rx_one(&m, buf[1], size[1]) == 0 && !m.amsdu[0][5].open);
	/* A one-subframe A-MSDU (first and last) leaves nothing open. */
	part.first = part.last = 1;
	part.pn = 10;
	part.seq = 2;
	size[1] = make_mh(buf[1], sizeof(buf[1]), &part);
	assert(rx_one(&m, buf[1], size[1]) == 1 && !m.amsdu[0][5].open);
	/* After a rekey (reset_pn), an A-MSDU of the new key at a low PN
	 * rebases, and its subframes join it.
	 */
	m.reset[0][5] = 1;
	part.first = 1;
	part.last = 0;
	part.pn = 1;
	part.seq = 3;
	size[1] = make_mh(buf[1], sizeof(buf[1]), &part);
	assert(rx_one(&m, buf[1], size[1]) == 1 && !m.reset[0][5]);
	part.first = 0;
	part.last = 1;
	size[1] = make_mh(buf[1], sizeof(buf[1]), &part);
	assert(rx_one(&m, buf[1], size[1]) == 1 && m.pn[0][5] == 1);
	/* A malformed descriptor: frame past the end of the buffer. */
	buf[1][WCN_RXD_SIZE + 2] = 0x00;
	buf[1][WCN_RXD_SIZE + 3] = 0x07;	/* 1792 > 1676 - 56 */
	assert(rx_one(&m, buf[1], 1676) == -EPROTO);
}

static void defrag_cases(void)
{
	static struct rx_model m;
	unsigned char first[1600], later[2][1600], buf[1676], want[2400];
	unsigned int n, size, wlen;
	struct mpdu_part part = { .seq = 40, .tid = 0, .pn = 500, .cipher = 2 };

	/* Three fragments of one 3000-byte MSDU: the first an 802.3 frame
	 * with the SNAP header found (snap_hdr_present), the later ones the
	 * two addresses and their bytes.
	 */
	memset(&m, 0, sizeof(m));
	n = eth_frame(first, 0x02, 1200, 0x31);
	memcpy(want, first, n);
	wlen = n;
	for (unsigned int i = 0; i < 2; i++) {
		memcpy(later[i], first, 12);
		memset(later[i] + 12, 0x41 + i, 500);
		memcpy(want + wlen, later[i] + 12, 500);
		wlen += 500;
	}
	part.eth = first;
	part.len = n;
	part.snap = 1;
	part.more = 1;
	size = make_mh(buf, sizeof(buf), &part);
	assert(rx_one(&m, buf, size) == WCN_FRAG_HELD);
	part.snap = 0;
	for (unsigned int i = 0; i < 2; i++) {
		part.frag = i + 1;
		part.pn = 501 + i;
		part.more = i == 0;
		part.eth = later[i];
		part.len = 512;
		size = make_mh(buf, sizeof(buf), &part);
		assert(rx_one(&m, buf, size) == (i ? 1 : WCN_FRAG_HELD));
	}
	assert(m.n == 1 && m.out_len[0] == wlen && !memcmp(m.out[0], want, wlen));
	assert(m.pn[0][0] == 502 && !m.defrag[0].used);
	/* A later fragment with no first one, the wrong frag_num, another
	 * seq_num or a PN gap: dropped; the held first fragment stays.
	 */
	part.frag = 1;
	part.pn = 503;
	part.more = 1;
	size = make_mh(buf, sizeof(buf), &part);
	assert(rx_one(&m, buf, size) == WCN_FRAG_DROP);
	part.frag = 0;
	part.seq = 41;
	part.pn = 510;
	part.snap = 1;
	part.eth = first;
	part.len = n;
	size = make_mh(buf, sizeof(buf), &part);
	assert(rx_one(&m, buf, size) == WCN_FRAG_HELD);
	part.snap = 0;
	part.eth = later[0];
	part.len = 512;
	part.frag = 2;
	part.pn = 511;
	size = make_mh(buf, sizeof(buf), &part);
	assert(rx_one(&m, buf, size) == WCN_FRAG_DROP);	/* frag_num 2 */
	part.frag = 1;
	part.seq = 42;
	size = make_mh(buf, sizeof(buf), &part);
	assert(rx_one(&m, buf, size) == WCN_FRAG_DROP);	/* seq_num */
	part.seq = 41;
	part.pn = 512;
	size = make_mh(buf, sizeof(buf), &part);
	assert(rx_one(&m, buf, size) == WCN_FRAG_DROP);	/* PN gap */
	part.pn = 511;
	part.more = 0;
	size = make_mh(buf, sizeof(buf), &part);
	assert(rx_one(&m, buf, size) == 1 && m.out_len[1] == n + 500);
	/* A replayed first fragment (PN not above the last): dropped. */
	part.frag = 0;
	part.more = 1;
	part.seq = 43;
	part.pn = 511;
	part.snap = 1;
	part.eth = first;
	part.len = n;
	size = make_mh(buf, sizeof(buf), &part);
	assert(rx_one(&m, buf, size) == WCN_FRAG_REPLAY);
	/* A frame past 14 + 2304 bytes: the fragment that overflows is
	 * dropped.
	 */
	part.pn = 520;
	size = make_mh(buf, sizeof(buf), &part);
	assert(rx_one(&m, buf, size) == WCN_FRAG_HELD);
	part.snap = 0;
	part.eth = later[1];
	part.len = 1100;
	memset(later[1] + 12, 0x55, 1088);
	part.frag = 1;
	part.pn = 521;
	size = make_mh(buf, sizeof(buf), &part);
	assert(rx_one(&m, buf, size) == WCN_FRAG_HELD);	/* 1214 + 1088 */
	part.frag = 2;
	part.pn = 522;
	part.len = 29;				/* 2302 + 17 > 2318 */
	size = make_mh(buf, sizeof(buf), &part);
	assert(rx_one(&m, buf, size) == WCN_FRAG_DROP);
	part.len = 28;				/* 2302 + 16 = 2318 */
	part.more = 0;
	size = make_mh(buf, sizeof(buf), &part);
	assert(rx_one(&m, buf, size) == 1 && m.out_len[2] == WCN_DEFRAG_MAX);
	/* Four TIDs start a fragment each: three nodes, the oldest goes. */
	part.frag = 0;
	part.more = 1;
	part.snap = 1;
	part.eth = first;
	part.len = n;
	for (unsigned int t = 1; t <= 4; t++) {
		part.tid = t;
		part.pn = 1;
		size = make_mh(buf, sizeof(buf), &part);
		assert(rx_one(&m, buf, size) == WCN_FRAG_HELD);
	}
	for (unsigned int i = 0; i < WCN_DEFRAG_NODES; i++)
		assert(m.defrag[i].used && m.defrag[i].tid != 1);
	part.tid = 1;
	part.frag = 1;
	part.pn = 2;
	part.snap = 0;
	part.eth = later[0];
	part.len = 512;
	size = make_mh(buf, sizeof(buf), &part);
	assert(rx_one(&m, buf, size) == WCN_FRAG_DROP);
	assert(m.replays == 1 && m.frag_drops == 6);
}

/* The daily reorder buffer (station-rx.h wcn_ro, cdba942 reorder.c) as
 * datapath.c drives it: MSDUs are numbered records; out applies the PN
 * replay check per MPDU after reordering (datapath.c ro_out) and records
 * what reaches the stack; drop counts what is freed. Every MSDU must end
 * exactly once, delivered or freed.
 */
struct msdu {
	struct msdu *next;
	unsigned short seq;
	unsigned int id;
};
struct ro_model {
	struct wcn_ro ro;
	struct wcn_ro_ops ops;
	__u64 pn;
	_Bool reset;
	unsigned int made, delivered, freed, replays, placeholders;
	unsigned int out_id[512], out_seq[512];
	struct msdu pool[512];
};
static void m_link(void *tail, void *msdu)
{
	((struct msdu *)tail)->next = msdu;
}
static void m_drop(void *ctx, void *head)
{
	struct ro_model *m = ctx;

	for (struct msdu *p = head; p; p = p->next)
		m->freed++;
}
static void m_out(void *ctx, struct wcn_ro *ro, struct wcn_ro_pkt *p)
{
	struct ro_model *m = ctx;
	unsigned int n = 0;

	assert(ro == &m->ro);
	if (!p->head) {
		m->placeholders++;
		return;
	}
	for (struct msdu *q = p->head; q; q = q->next)
		n++;
	assert(n == p->msdu_num && p->last);
	if (!wcn_rx_pn_accept(&m->pn, &m->reset, p->pn)) {
		m->replays++;
		m->freed += n;
		return;
	}
	for (struct msdu *q = p->head; q; q = q->next) {
		assert(q->seq == p->seq);
		m->out_seq[m->delivered] = q->seq;
		m->out_id[m->delivered++] = q->id;
	}
}
static void ro_init(struct ro_model *m, unsigned short start)
{
	memset(m, 0, sizeof(*m));
	m->ops = (struct wcn_ro_ops){ m_link, m_out, m_drop, m };
	assert(!wcn_ro_start(&m->ro, start, 64, 25));
}
/* One MSDU of SEQ (PN 1000 + SEQ unless given), LAST of its MPDU. */
static int ro_put(struct ro_model *m, unsigned short seq, __u64 pn,
		  _Bool last, unsigned long now)
{
	struct msdu *q = &m->pool[m->made];

	assert(m->made < 512);
	q->next = 0;
	q->seq = seq;
	q->id = m->made++;
	return wcn_ro_insert(&m->ro, &m->ops, seq, pn ? pn : 1000u + seq, last,
			     q, now);
}
static void ro_seqs(const struct ro_model *m, unsigned int from,
		    const unsigned short *want, unsigned int n)
{
	assert(m->delivered == from + n);
	for (unsigned int i = 0; i < n; i++)
		assert(m->out_seq[from + i] == want[i]);
}
static void ro_balanced(const struct ro_model *m)
{
	unsigned int held = 0;

	for (unsigned int i = 0; i < WCN_RO_SLOTS; i++)
		for (struct msdu *q = m->ro.pkt[i].head; q; q = q->next)
			held++;
	assert(m->made == m->delivered + m->freed + held);
}

static void reorder_cases(void)
{
	static struct ro_model m;
	static const unsigned short in_order[] = { 102, 103, 104 };
	static const unsigned short amsdu[] = { 105, 105, 105, 106 };
	static const unsigned short after_gap[] = { 108, 109, 110 };
	static const unsigned short wrap[] = { 4093, 4094, 4095, 0, 1 };
	unsigned int d;

	/* Window helpers modulo 4096 (seqno_leq). */
	assert(wcn_seq_leq(5, 5) && wcn_seq_leq(5, 6) && !wcn_seq_leq(6, 5));
	assert(wcn_seq_leq(4095, 0) && wcn_seq_leq(4000, 1950) &&
	       !wcn_seq_leq(4000, 1953));
	assert(wcn_seq_sub(3, 5) == 4094 && wcn_seq_add(4094, 5) == 3);
	assert(wcn_seq_leq(0, 2047) && !wcn_seq_leq(0, 2048) &&
	       wcn_seq_leq(2048, 0));

	/* A session: the window size decides the buffer (2 x, at least 64,
	 * at most WCN_RO_SLOTS); an active one or a window of 0 is refused.
	 */
	ro_init(&m, 100);
	assert(m.ro.mask == 127 && m.ro.win_limit == 163 && m.ro.win_tail == 99);
	assert(wcn_ro_start(&m.ro, 0, 64, 25) == -EINVAL);
	{
		struct wcn_ro r = { 0 };

		assert(!wcn_ro_start(&r, 0, 16, 25) && r.mask == 63);
		r.active = 0;
		assert(wcn_ro_start(&r, 0, 65, 25) == -EINVAL);
		assert(wcn_ro_start(&r, 0, 0, 25) == -EINVAL);
	}

	/* In order: each MPDU goes out at once. */
	assert(!ro_put(&m, 100, 0, 1, 0) && !ro_put(&m, 101, 0, 1, 0));
	assert(m.delivered == 2 && !m.ro.buff_cnt && m.ro.win_start == 102);

	/* a test run: inside an A-MPDU an earlier MPDU after later ones (the 16
	 * "older seq" PN drops). Held, then delivered in order with rising
	 * PNs: no replay drop.
	 */
	assert(!ro_put(&m, 103, 0, 1, 0) && !ro_put(&m, 104, 0, 1, 0));
	assert(m.delivered == 2 && m.ro.buff_cnt == 2 && m.ro.armed &&
	       m.ro.deadline == 25);
	assert(!ro_put(&m, 102, 0, 1, 3));
	ro_seqs(&m, 2, in_order, 3);
	assert(!m.replays && !m.ro.buff_cnt && !m.ro.armed &&
	       m.ro.win_start == 105);

	/* An A-MSDU of three subframes (one PN) after the next MPDU: the
	 * subframes join their MPDU, which goes out whole, then 106.
	 */
	assert(!ro_put(&m, 106, 0, 1, 4));
	assert(!ro_put(&m, 105, 0, 0, 4) && !ro_put(&m, 105, 0, 0, 4));
	assert(m.delivered == 5 && m.ro.pkt[105 & 127].msdu_num == 2);
	/* a subframe with another PN does not join: freed */
	assert(ro_put(&m, 105, 999, 0, 4) == -EINVAL && m.freed == 1);
	assert(!ro_put(&m, 105, 0, 1, 4));
	ro_seqs(&m, 5, amsdu, 4);
	assert(!m.replays && m.ro.win_start == 107);

	/* A retransmission below the window, and a second copy of a held
	 * MPDU: both freed, nothing delivered twice.
	 */
	assert(ro_put(&m, 104, 0, 1, 5) == -EINVAL);
	assert(!ro_put(&m, 108, 0, 1, 5) && ro_put(&m, 108, 0, 1, 5) == -EINVAL);
	assert(m.freed == 3 && m.delivered == 9);
	ro_balanced(&m);

	/* A hole that never fills: held MPDUs leave at the timeout (100 ms,
	 * 25 ticks here), in order; the late frame is then below the window.
	 */
	assert(!ro_put(&m, 109, 0, 1, 6) && !ro_put(&m, 110, 0, 1, 7));
	assert(m.ro.armed && m.ro.deadline == 30);
	assert(!wcn_ro_timeout(&m.ro, &m.ops, 29) && m.delivered == 9);
	assert(!wcn_ro_timeout(&m.ro, &m.ops, 30));
	ro_seqs(&m, 9, after_gap, 3);
	/* nothing held any more: the timer stops, the count restarts */
	assert(m.ro.win_start == 111 && !m.ro.armed && !m.ro.timeouts);
	assert(ro_put(&m, 107, 0, 1, 31) == -EINVAL);
	ro_balanced(&m);

	/* The window moves past held MPDUs when a frame lands beyond its
	 * end (greater_than_seqhi): everything before the new start leaves.
	 */
	assert(!ro_put(&m, 112, 0, 1, 40) && !ro_put(&m, 114, 0, 1, 40));
	d = m.delivered;
	assert(!ro_put(&m, 111 + 64 + 3, 0, 1, 41));
	assert(m.delivered == d + 2 && m.out_seq[d] == 112 &&
	       m.out_seq[d + 1] == 114);
	assert(m.ro.win_start == wcn_seq_sub(111 + 64 + 3, 63) &&
	       m.ro.buff_cnt == 1);

	/* BAR: the sender gave up up to its start; what is held before it
	 * leaves, then what is in order from there.
	 */
	d = m.delivered;
	wcn_ro_bar(&m.ro, &m.ops, 111 + 64 + 4, 42);
	assert(m.delivered == d + 1 && m.ro.win_start == 111 + 64 + 4 &&
	       !m.ro.buff_cnt);
	wcn_ro_bar(&m.ro, &m.ops, 100, 42);		/* behind: nothing */
	assert(m.ro.win_start == 111 + 64 + 4);

	/* A replay inside the window: in sequence but with a PN at or below
	 * the last delivered one. The check after reordering drops it.
	 */
	{
		unsigned short s0 = m.ro.win_start;

		d = m.delivered;
		assert(!ro_put(&m, s0, 5000, 1, 43));
		assert(!ro_put(&m, s0 + 1, 4000, 1, 43));
		assert(m.delivered == d + 1 && m.replays == 1);
		/* a filter event fills a hole without delivering anything */
		assert(!ro_put(&m, s0 + 3, 5003, 1, 44));
		assert(!wcn_ro_insert(&m.ro, &m.ops, s0 + 2, 0, 1, 0, 44));
		assert(m.placeholders == 1 && m.delivered == d + 2 &&
		       m.out_seq[d + 1] == s0 + 3u && !m.ro.buff_cnt);
	}
	ro_balanced(&m);

	/* DELBA: what is in order leaves, the rest is freed; the session
	 * ends. An MPDU whose last subframe never came is not in order.
	 * Later frames bypass the session (datapath_reorder: not active).
	 */
	{
		unsigned short s0 = m.ro.win_start;
		unsigned int f = m.freed;

		d = m.delivered;
		assert(!ro_put(&m, s0 + 1, 6001, 1, 50));
		assert(!ro_put(&m, s0 + 2, 6002, 0, 50));
		assert(!ro_put(&m, s0, 6000, 0, 50));
		wcn_ro_stop(&m.ro, &m.ops);
		assert(m.freed == f + 3 && m.delivered == d && !m.ro.active &&
		       !m.ro.buff_cnt);
	}
	ro_balanced(&m);

	/* Across the 4095 -> 0 wrap. */
	ro_init(&m, 4093);
	assert(!ro_put(&m, 0, 2000, 1, 0) && !ro_put(&m, 4095, 1999, 1, 0));
	assert(!ro_put(&m, 1, 2001, 1, 0) && !ro_put(&m, 4094, 1998, 1, 0));
	assert(!ro_put(&m, 4093, 1997, 1, 0));
	ro_seqs(&m, 0, wrap, 5);
	assert(!m.replays && m.ro.win_start == 2);

	/* A session that never recovers gives up after
	 * WCN_RO_MAX_TIMEOUTS timeouts in a row with MPDUs still held (the
	 * vendor then sends DELBA): every round leaves a hole before a held
	 * MPDU and one more after it.
	 */
	ro_init(&m, 10);
	{
		unsigned long now = 0;
		int gave_up = 0, rounds = 0;

		assert(!ro_put(&m, 11, 0, 1, now));
		while (!gave_up) {
			assert(!ro_put(&m, m.ro.win_start + 3, 0, 1, now));
			assert(m.ro.armed && m.ro.buff_cnt == 2);
			now += 25;
			gave_up = wcn_ro_timeout(&m.ro, &m.ops, now);
			rounds++;
			assert(gave_up || m.ro.timeouts == (unsigned int)rounds);
		}
		assert(rounds == WCN_RO_MAX_TIMEOUTS + 1 && !m.ro.active &&
		       !m.ro.buff_cnt && !m.replays);
	}
	ro_balanced(&m);
}

/* The command-port header (WCN_HDR_*): the three type bits only, the
 * resume bit accepted. The messages are the tablet's (pstore): the
 * POWER_SAVE reply 08 05 0c 00 32 b2 fb ff 00 9f 00 00 that the reopen
 * found before its SYNC reply, and an event with the resume bit during
 * the POWER_SAVE wait.
 */
static void hdr_cases(void)
{
	unsigned char reply[28] = { 0x08, 5, 12, 0, 0x32, 0xb2, 0xfb, 0xff,
				    0, 0x9f };
	unsigned char event[24] = { 0x09, 129, 16, 0, 1, 2, 3, 4 };
	unsigned char plain[24] = { 0x01, 129, 16, 0 };
	unsigned char data[16] = { 0x02, 0, 16, 0 };
	unsigned char list[16] = { 0x0c, 0, 3 };
	unsigned int stamp = 0xfffbb232, sync = 4294802029u;

	assert(WCN_HDR_TYPE(reply[0]) == WCN_HDR_CMD &&
	       (reply[0] & WCN_HDR_RESUME));
	assert(WCN_HDR_TYPE(event[0]) == WCN_HDR_EVENT);
	assert(WCN_HDR_TYPE(list[0]) == 4);
	/* Framing: plen within the bytes received, at least the header. */
	assert(!wcn_hdr_framed(reply, sizeof(reply), WCN_HDR_CMD));
	assert(wcn_hdr_framed(reply, sizeof(reply), WCN_HDR_EVENT) == -EPROTO);
	assert(!wcn_hdr_framed(event, sizeof(event), WCN_HDR_EVENT));
	assert(!wcn_hdr_framed(plain, sizeof(plain), WCN_HDR_EVENT));
	assert(wcn_hdr_framed(event, 15, WCN_HDR_EVENT) == -EPROTO);
	assert(wcn_hdr_framed(event, 11, WCN_HDR_EVENT) == -EPROTO);
	event[2] = 11;
	assert(wcn_hdr_framed(event, sizeof(event), WCN_HDR_EVENT) == -EPROTO);
	event[2] = 16;
	/* The reopen's SYNC wait ("cmd 9 ... unexpected reply"):
	 * daily drops the old POWER_SAVE reply and any event; the trial
	 * paths drop only the coex event.
	 */
	assert(wcn_cmd_stale(reply, sizeof(reply), 9, sync, 0x90, 1));
	assert(!wcn_cmd_stale(reply, sizeof(reply), 9, sync, 0x90, 0));
	assert(!wcn_cmd_stale(reply, sizeof(reply), 5, stamp, 0x90, 1));
	assert(wcn_cmd_stale(event, sizeof(event), 9, sync, 0x90, 1));
	assert(!wcn_cmd_stale(event, sizeof(event), 9, sync, 0x90, 0));
	event[1] = 0x90;
	assert(wcn_cmd_stale(event, sizeof(event), 9, sync, 0x90, 0));
	assert(!wcn_cmd_stale(event, 12, 9, sync, 0x90, 0));
	assert(wcn_cmd_stale(event, 12, 9, sync, 0x90, 1));
	event[1] = 129;
	/* The station's wait for POWER_SAVE (ctx 0, command 5, STAMP). */
	assert(wcn_wait_class(event, sizeof(event), 1092, 0, 5, stamp) ==
	       WCN_WAIT_EVENT);
	assert(wcn_wait_class(reply, sizeof(reply), 1092, 0, 5, stamp) ==
	       WCN_WAIT_REPLY);
	assert(wcn_wait_class(reply, sizeof(reply), 1092, 0, 5, stamp + 1) ==
	       WCN_WAIT_MISMATCH);
	assert(wcn_wait_class(reply, sizeof(reply), 1092, 1, 5, stamp) ==
	       WCN_WAIT_MISMATCH);
	assert(wcn_wait_class(reply, sizeof(reply), 1092, 0, 13, stamp) ==
	       WCN_WAIT_MISMATCH);
	assert(wcn_wait_class(reply, 11, 1092, 0, 5, stamp) == WCN_WAIT_BAD);
	assert(wcn_wait_class(reply, sizeof(reply), 20, 0, 5, stamp) ==
	       WCN_WAIT_BAD);
	assert(wcn_wait_class(reply, 0, 1092, 0, 5, stamp) == WCN_WAIT_BAD);
	assert(wcn_wait_class(data, sizeof(data), 1092, 0, 5, stamp) ==
	       WCN_WAIT_OTHER);
	assert(wcn_wait_class(list, sizeof(list), 1092, 0, 5, stamp) ==
	       WCN_WAIT_OTHER);
	reply[0] = 0x00;
	assert(wcn_wait_class(reply, sizeof(reply), 1092, 0, 5, stamp) ==
	       WCN_WAIT_REPLY);
	reply[0] = 0x20 | WCN_HDR_RESUME;
	assert(wcn_wait_class(reply, sizeof(reply), 1092, 1, 5, stamp) ==
	       WCN_WAIT_REPLY);
}

int main(void)
{
	hdr_cases();
	pn_cases();
	pn_drop_cases();
	ba_cases();
	scan_cases();
	key_cases();
	connect_cases();
	rsn_cases();
	ssid_cases();
	rxd_cases();
	amsdu_cases();
	defrag_cases();
	reorder_cases();
	puts("check-station: command-port header, PN rekey, PN drop kinds, BA event, scan event, same key, connect params, RSN capabilities, scan SSID list, RX descriptor bits, A-MSDU subframes, fragment reassembly, reorder buffer passed");
	return 0;
}
