// SPDX-License-Identifier: GPL-2.0-only
/* One bounded station window, no Android or vendor netlink interface. */
#include "station.h"
#include "station-rx.h"

static unsigned int station_channel = 1;
module_param(station_channel, uint, 0400);
MODULE_PARM_DESC(
	station_channel,
	"single-channel trial: one legal owner AP channel (1-11, 36-48, 149-161)");

static bool scan_wide;
module_param(scan_wide, bool, 0400);
/* Only the stage-5 station (stage 5, and the WLAN
 * client of stage 8) reads it; every other path is as without it.
 */
bool wcn_daily;
module_param_named(daily, wcn_daily, bool, 0400);
MODULE_PARM_DESC(daily, "stage-5 station without a window: every US channel, scans at any time, any number of associations, PTK and GTK rekeys; ends with the client");
/* Active-capable channels measured with the vendor kernel under US:DFS-FCC. */
static const u8 high[] = { 36, 40, 44, 48, 149, 153, 157, 161, 165 };
static int run_scan(struct control *c, struct station *s,
                    struct cfg80211_scan_request *r);

/* The first condition that refuses a scan request, or NULL. */
static const char *scan_refusal(const struct station *s,
				const struct cfg80211_scan_request *r)
{
	bool daily = wcn_daily && s->fullmac;

	if (!s->scan_enabled)
		return "scan disabled";
	/* Daily: any number of scans, also while connected (the worker
	 * owns the command RX port; fullmac_daily_scan).
	 */
	if (!daily && s->scanned)
		return "already scanned";
	if (memcmp(s->country, "US", 2))
		return "country not US";
	if (r->wdev != &s->wdev)
		return "other wdev";
	/* Daily, cdba942 sprdwl_cfg80211_scan: any SSID list (directed
	 * scans, fullmac_daily_scan); no SSID at all (passive) is -EINVAL
	 * there and refused here.
	 */
	if (daily && !r->n_ssids)
		return "no SSID (passive scan)";
	if (!daily && (r->n_ssids != 1 || r->ssids[0].ssid_len))
		return "not one wildcard SSID";
	if (!s->fullmac && r->ie_len)
		return "IEs without fullmac";
	/* Colocated discovery constrains only 6 GHz; no such band here.
	 * FLUSH is cfg80211's own (it drops older BSS entries at scan done).
	 */
	if (r->flags & ~(scan_wide ? NL80211_SCAN_FLAG_COLOCATED_6GHZ :
			 daily ? NL80211_SCAN_FLAG_FLUSH |
				 NL80211_SCAN_FLAG_COLOCATED_6GHZ : 0))
		return "flags";
	if (daily ? !r->n_channels || r->n_channels > ARRAY_SIZE(s->wide) :
		    r->n_channels != (scan_wide ? 20 : 1))
		return "channel count";
	return NULL;
}

int station_scan(struct wiphy *wiphy, struct cfg80211_scan_request *r)
{
	struct station *s = wiphy_priv(wiphy);
	struct cfg80211_scan_info info = {};
	const char *refusal;

	/* Vendor SCAN encodes a wildcard and a passive scan identically.
	 * Never promise passive operation. Only accept explicit wildcard
	 * active scan on channels on which initiating is permitted.
	 */
	if (scan_wide)
		wiphy_info(wiphy, "wide request: enabled=%d used=%d country=%.2s wdev=%d ssids=%d first_len=%d ie=%zu flags=%x channels=%u\n",
			   s->scan_enabled, s->scanned, s->country,
			   r->wdev == &s->wdev, r->n_ssids,
			   r->n_ssids ? r->ssids[0].ssid_len : -1,
			   r->ie_len, r->flags, r->n_channels);
	refusal = scan_refusal(s, r);
	if (refusal && wcn_daily && s->fullmac) {
		dev_info_ratelimited(&wiphy->dev, "scan refused: %s, enabled=%d country %*ph wdev=%d ssids=%d first_len=%d ie=%zu flags=%x channels=%u\n",
				     refusal, s->scan_enabled, 2, s->country,
				     r->wdev == &s->wdev, r->n_ssids,
				     r->n_ssids ? r->ssids[0].ssid_len : -1,
				     r->ie_len, r->flags, r->n_channels);
		return -EOPNOTSUPP;
	}
	if (wcn_daily && s->fullmac)
		return fullmac_daily_scan(s, r);
	if (refusal) {
		/* Later requests (the supplicant's) are refused by design. */
		if (!s->scanned)
			wiphy_info(wiphy, "scan refused: %s, country '%.2s' (%*ph), ssids=%d ie=%zu flags=%x channels=%u: -EOPNOTSUPP\n",
				   refusal, s->country, 2, s->country,
				   r->n_ssids, r->ie_len, r->flags,
				   r->n_channels);
		return -EOPNOTSUPP;
	}
	for (unsigned int i = 0; i < r->n_channels; i++)
		if (r->channels[i]->flags & (IEEE80211_CHAN_DISABLED |
		    IEEE80211_CHAN_NO_IR | IEEE80211_CHAN_RADAR)) {
			wiphy_info(wiphy, "scan refused: channel %u flags %#x: -EPERM\n",
				   r->channels[i]->center_freq,
				   r->channels[i]->flags);
			return -EPERM;
		}
	if (r->ie_len) {
		u8 *body;
		const u8 *reply;
		size_t n;
		if (r->ie_len > 255)
			return -EINVAL;
		body = kmalloc(3 + r->ie_len, GFP_KERNEL);
		if (!body)
			return -ENOMEM;
		body[0] = 1;
		put_unaligned_le16(r->ie_len, body + 1);
		memcpy(body + 3, r->ie, r->ie_len);
		s->scan_result = wcn_cmd(s->control, 25, body, 3 + r->ie_len,
					 &reply, &n);
		kfree(body);
	}
	s->scanned = true;
	if (!s->scan_result)
		s->scan_result = run_scan(s->control, s, r);
	if (s->scan_result)
		wiphy_info(wiphy, "scan aborted: %d\n", s->scan_result);
	info.aborted = !!s->scan_result;
	cfg80211_scan_done(r, &info);
	/* Leave the BSS cache registered for the userspace dump. */
	if (s->scan_result)
		complete(&s->start);
	return 0;
}

static void reg_notify(struct wiphy *w, struct regulatory_request *r)
{
	struct station *s = wiphy_priv(w);

	memcpy(s->country, r->alpha2, 2);
	wiphy_info(w, "regulatory notifier: %.2s by %s\n", r->alpha2,
		   reg_initiator_name(r->initiator));
}

/* Daily: the 4.14 SET_REGDOM body of run_scan's wide trial for every
 * registered channel, one rule per group (2.4 GHz, 5 GHz 36-48, 5 GHz
 * 149-165), groups without an enabled channel left out. Each enabled
 * channel's rule must cover its whole group, without flags.
 */
int station_regdom_rule(struct station *s, u8 *rule, size_t size)
{
	static const int lo[] = { 2402000, 5170000, 5735000 };
	static const int hi[] = { 2472000, 5250000, 5835000 };
	struct wiphy *w = s->wdev.wiphy;
	bool used[3] = {};
	int n = 0;

	if (size < 8 + 3 * 28)
		return -EINVAL;
	memset(rule, 0, 8 + 3 * 28);
	rule[4] = s->country[0];
	rule[5] = s->country[1];
	for (int b = NL80211_BAND_2GHZ; b <= NL80211_BAND_5GHZ; b++) {
		struct ieee80211_supported_band *sb = w->bands[b];

		for (int i = 0; sb && i < sb->n_channels; i++) {
			struct ieee80211_channel *ch = &sb->channels[i];
			const struct ieee80211_reg_rule *rr;
			int g = b == NL80211_BAND_2GHZ ? 0 : ch->hw_value < 149 ? 1 : 2;
			u8 *p = rule + 8 + 28 * g;

			if (ch->flags & IEEE80211_CHAN_DISABLED)
				continue;
			rcu_read_lock();
			rr = freq_reg_info(w, MHZ_TO_KHZ(ch->center_freq));
			if (IS_ERR(rr) || (rr->flags & ~NL80211_RRF_AUTO_BW) ||
			    rr->has_wmm || rr->freq_range.start_freq_khz > lo[g] ||
			    rr->freq_range.end_freq_khz < hi[g] ||
			    rr->freq_range.max_bandwidth_khz < 20000) {
				rcu_read_unlock();
				dev_info(&s->control->pdev->dev,
					 "scan refused: no plain rule over %d-%d kHz for %u MHz: -EPERM\n",
					 lo[g], hi[g], ch->center_freq);
				return -EPERM;
			}
			if (!used[g]) {
				put_unaligned_le32(lo[g], p);
				put_unaligned_le32(hi[g], p + 4);
				put_unaligned_le32(20000, p + 8);
				put_unaligned_le32(rr->power_rule.max_antenna_gain, p + 12);
				put_unaligned_le32(min_t(u32, rr->power_rule.max_eirp,
							 g == 1 ? 2300 : 3000), p + 16);
				used[g] = true;
			}
			rcu_read_unlock();
		}
	}
	for (int g = 0; g < 3; g++)
		if (used[g]) {
			if (g != n)
				memmove(rule + 8 + 28 * n, rule + 8 + 28 * g, 28);
			n++;
		}
	memset(rule + 8 + 28 * n, 0, 28 * (3 - n));
	put_unaligned_le32(n, rule);
	return n;
}

static const struct cfg80211_ops station_ops = { .scan = station_scan };
static netdev_tx_t no_data(struct sk_buff *skb, struct net_device *ndev)
{
	dev_kfree_skb_any(skb);
	ndev->stats.tx_dropped++;
	return NETDEV_TX_OK;
}
static const struct net_device_ops station_netops = { .ndo_start_xmit =
							      no_data };

static int run_scan(struct control *c, struct station *s,
                    struct cfg80211_scan_request *r)
{
	/* cdba942 sprdwl_cmd_scan and sprdwl_scan's variable tail. Empty
	 * wildcard contributes no SSID bytes; count is present even on 2G.
	 */
	struct {
		__le32 channels, reserved;
		__le16 ssid_bytes, count_5g, channel_5g[ARRAY_SIZE(high)];
	} __packed scan = {};
	size_t scan_len = offsetof(typeof(scan), channel_5g);
	unsigned int nhigh = 0;
	unsigned long deadline = jiffies + msecs_to_jiffies(4000);
	const u8 *rx, *frame;
	size_t n;
	int ret, bss = 0;

	/* Encode the 4.14 reg_rule, NOT struct ieee80211_reg_rule from 7.3.
	 * Restrict the rule to the one supported 20-MHz channel.
	 */
	u8 rule[8 + 3 * 28] = { [4] = 'U', [5] = 'S' };
	const struct ieee80211_reg_rule *rr;
	u8 ctx = c->ctx;

	for (unsigned int i = 0; i < r->n_channels; i++) {
		struct ieee80211_channel *ch = r->channels[i];
		int freq = ch->center_freq * 1000;
		unsigned int group = !scan_wide || ch->band == NL80211_BAND_2GHZ ? 0 :
			(ch->hw_value < 149 ? 1 : 2);
		u8 *g = rule + 8 + 28 * group;
		/* Limit each contiguous rule to the observed vendor band/limit. */
		int lo = !scan_wide ? freq - 10000 : (int[]){2402000,5170000,5735000}[group];
		int hi = !scan_wide ? freq + 10000 : (int[]){2472000,5250000,5835000}[group];
		rcu_read_lock();
		rr = freq_reg_info(s->wdev.wiphy, freq);
		if (IS_ERR(rr)) {
			rcu_read_unlock();
			dev_info(&c->pdev->dev, "scan refused: no rule for %d kHz (%ld): -EPERM\n",
				 freq, PTR_ERR(rr));
			return -EPERM;
		}
		if ((rr->flags & ~NL80211_RRF_AUTO_BW) || rr->has_wmm ||
		    rr->freq_range.start_freq_khz > lo ||
		    rr->freq_range.end_freq_khz < hi ||
		    rr->freq_range.max_bandwidth_khz < 20000) {
			dev_info(&c->pdev->dev, "scan refused: rule %u-%u kHz bw %u flags %#x wmm %d for %d-%d kHz: -EPERM\n",
				 rr->freq_range.start_freq_khz,
				 rr->freq_range.end_freq_khz,
				 rr->freq_range.max_bandwidth_khz, rr->flags,
				 rr->has_wmm, lo, hi);
			rcu_read_unlock();
			return -EPERM;
		}
		put_unaligned_le32(lo, g);
		put_unaligned_le32(hi, g + 4);
		put_unaligned_le32(20000, g + 8);
		put_unaligned_le32(rr->power_rule.max_antenna_gain, g + 12);
		put_unaligned_le32(min_t(u32, rr->power_rule.max_eirp,
			ch->band == NL80211_BAND_5GHZ && ch->hw_value < 149 ? 2300 : 3000), g + 16);
		rcu_read_unlock();
		if (ch->band == NL80211_BAND_2GHZ)
			scan.channels |= cpu_to_le32(BIT(ch->hw_value - 1));
		else {
			if (nhigh >= ARRAY_SIZE(high))
				return -EINVAL;
			scan.channel_5g[nhigh++] = cpu_to_le16(ch->hw_value);
		}
	}
	rule[0] = scan_wide ? 3 : 1;
	c->ctx = 0;
	ret = wcn_cmd(c, 2, rule, 8 + 28 * rule[0], &rx, &n);
	c->ctx = ctx;
	if (ret)
		return ret;
	scan.count_5g = cpu_to_le16(nhigh);
	scan_len += 2 * nhigh;
	dev_info(&c->pdev->dev, "scan requested channels=%u bitmap=%x high=%u\n",
		r->n_channels, le32_to_cpu(scan.channels), nhigh);
	ret = wcn_cmd(c, 11, &scan, scan_len, &rx, &n);
	if (ret)
		return ret;
	dev_info(&c->pdev->dev, "SCAN ACK payload=%zu\n", n);
	/* SCAN v3 returns a header-only ACK. State, when present, is LE32. */
	if (n && n != sizeof(__le32))
		return -EPROTO;
	if (n && get_unaligned_le32(rx)) {
		dev_err(&c->pdev->dev, "SCAN state=%u\n", get_unaligned_le32(rx));
		return -EPROTO;
	}
	while (time_before(jiffies, deadline)) {
		struct cfg80211_bss *entry;
		struct ieee80211_channel *ch = NULL;
		size_t len;

		ret = wcn_exchange(c->transport, NULL, 0, &rx, &n);
		if (ret)
			return ret;
		if (n >= 13 && (rx[0] & 15) == 1 && rx[1] == WCN_EVENT_COEX_BT) {
			dev_info(&c->pdev->dev, "scan: coex event BT %s skipped\n",
				 rx[12] ? "on" : "off");
			continue;
		}
		if (n < 13 || (rx[0] & 15) != 1 || rx[0] >> 5 != c->ctx ||
		    get_unaligned_le16(rx + 2) > n || get_unaligned_le16(rx + 2) < 13)
			return -EPROTO;
		n = get_unaligned_le16(rx + 2);
		if (rx[1] == 130) {
			if (rx[12] != 1)
				return -EIO;
			dev_info(&c->pdev->dev, "SCAN_DONE, %d BSS frames\n",
				 bss);
			return bss ? 0 : -ENODATA;
		}
		if (rx[1] != 131 || n < 24 || rx[12] != 4)
			return -EPROTO;
		for (unsigned int i = 0; i < r->n_channels; i++)
			if (r->channels[i]->hw_value == rx[13])
				ch = r->channels[i];
		if (!ch)
			return -EPROTO;
		len = get_unaligned_le16(rx + 22);
		frame = rx + 24;
		if (len != n - 24 || len < 36 ||
		    (!ieee80211_is_beacon(
			     cpu_to_le16(get_unaligned_le16(frame))) &&
		     !ieee80211_is_probe_resp(
			     cpu_to_le16(get_unaligned_le16(frame)))))
			return -EPROTO;
		entry = cfg80211_inform_bss_frame(
			s->wdev.wiphy, ch, (struct ieee80211_mgmt *)frame,
			len, (s8)rx[14] * 100, GFP_KERNEL);
		if (entry) {
			cfg80211_put_bss(s->wdev.wiphy, entry);
			bss++;
		}
	}
	return -ETIMEDOUT;
}

int wcn_station(struct control *c, const u8 *mac, unsigned int stage)
{
	bool scan = stage >= 4;
	bool fullmac = stage == 5;
	bool daily = fullmac && wcn_daily;
	struct wiphy *w;
	struct station *s;
	struct net_device *ndev;
	u8 open[8] = { 1 }; /* station mode, no WFA overrides */
	const u8 close = 1, *rx;
	size_t n;
	int ret;

	if (scan_wide && stage != 4)
		return -EINVAL;
	if (scan && (c->api[2] != 1 || c->api[11] != 3 || c->api[130] != 1 ||
		     c->api[131] != 1))
		return -EPROTONOSUPPORT;
	ether_addr_copy(open + 2, mac);
	ret = wcn_cmd(c, 3, open, sizeof(open), &rx, &n);
	if (ret)
		return ret;
	w = wiphy_new(fullmac ? &fullmac_ops : &station_ops, sizeof(*s));
	if (!w)
		return -ENOMEM;
	s = wiphy_priv(w);
	s->scan_enabled = scan;
	s->control = c;
	s->wdev.wiphy = w;
	s->fullmac = fullmac;
	if (fullmac) {
		fullmac_init(s);
		ret = fullmac_open(s);
		if (ret) {
			wcn_cmd(c, 4, &close, 1, &rx, &n);
			goto put;
		}
	}
	w->reg_notifier = reg_notify;
	init_completion(&s->start);
	set_wiphy_dev(w, &c->pdev->dev);
	s->chan.band = NL80211_BAND_2GHZ;
	s->chan.center_freq = 2412;
	s->chan.hw_value = 1;
	s->rates[0].bitrate = 10;
	s->rates[1].bitrate = 20;
	s->rates[2].bitrate = 55;
	s->rates[3].bitrate = 110;
	/* Daily: every channel of the wide trial; station_channel unused. */
	if (!scan_wide && scan && !daily) {
		unsigned int ch = station_channel;
		if ((ch >= 36 && ch <= 48 && !(ch % 4)) ||
		    (ch >= 149 && ch <= 161 && ch % 4 == 1)) {
			s->chan.band = NL80211_BAND_5GHZ;
			s->rates[0].bitrate = 60;
			s->rates[1].bitrate = 120;
			s->rates[2].bitrate = 240;
			s->rates[3].bitrate = 540;
		} else if (!ch || ch > 11) {
			ret = -EINVAL;
			goto put;
		}
		s->chan.hw_value = ch;
		s->chan.center_freq =
			ieee80211_channel_to_frequency(ch, s->chan.band);
	}
	s->band.channels = &s->chan;
	s->band.n_channels = 1;
	s->band.bitrates = s->rates;
	s->band.n_bitrates = ARRAY_SIZE(s->rates);
	w->bands[s->chan.band] = &s->band;
	if (scan_wide || daily) {
		for (int i = 0; i < 20; i++) {
			struct ieee80211_channel *ch = &s->wide[i];
			ch->band = i < 11 ? NL80211_BAND_2GHZ : NL80211_BAND_5GHZ;
			ch->hw_value = i < 11 ? i + 1 : high[i - 11];
			ch->center_freq = ieee80211_channel_to_frequency(ch->hw_value, ch->band);
		}
		s->band.channels = s->wide;
		s->band.n_channels = 11;
		s->band5.channels = s->wide + 11;
		s->band5.n_channels = ARRAY_SIZE(high);
		s->rate5[0].bitrate = 60;
		s->rate5[1].bitrate = 120;
		s->rate5[2].bitrate = 240;
		s->band5.bitrates = s->rate5;
		s->band5.n_bitrates = ARRAY_SIZE(s->rate5);
		w->bands[NL80211_BAND_5GHZ] = &s->band5;
	}
	w->interface_modes = BIT(NL80211_IFTYPE_STATION);
	w->signal_type = CFG80211_SIGNAL_TYPE_MBM;
	/* Daily: as many SSIDs as cdba942 sends (min(n_ssids, 9)). */
	w->max_scan_ssids = daily ? WCN_SCAN_SSIDS : 1;
	ether_addr_copy(w->perm_addr, open + 2);
	ret = wiphy_register(w);
	if (ret)
		goto put;
	ndev = alloc_netdev(0, "wlan%d", NET_NAME_ENUM, ether_setup);
	if (!ndev) {
		ret = -ENOMEM;
		goto unreg;
	}
	s->wdev.iftype = NL80211_IFTYPE_STATION;
	s->wdev.wiphy = w;
	s->wdev.netdev = ndev;
	ndev->ieee80211_ptr = &s->wdev;
	ndev->netdev_ops = fullmac ? &fullmac_netops : &station_netops;
	/* Daily: NAPI for the data ports (datapath.c); main.c's 2 s netdev
	 * watchdog (ndo_tx_timeout restarts the queue).
	 */
	if (daily) {
		netif_napi_add(ndev, &s->napi, datapath_poll);
		ndev->watchdog_timeo = 2 * HZ;
	}
	eth_hw_addr_set(ndev, open + 2);
	SET_NETDEV_DEV(ndev, &c->pdev->dev);
	netif_carrier_off(ndev);
	ret = register_netdev(ndev);
	if (ret)
		goto free_net;
	if (daily)
		fullmac_daily_start(s);
#ifdef WCN_SLEEP
	if (daily)
		wcn_sleep_station(s);
#endif
	/* wiphy_register replays the last regulatory request into
	 * reg_notify (7.3.6 wiphy_regulatory_register); log what it set.
	 */
	dev_info(&c->pdev->dev,
		 "%s registered, station ctx %d, scan %s, %us window, country '%.2s' (%*ph)\n",
		 ndev->name, c->ctx, scan ? "enabled" : "disabled",
		 fullmac ? (daily ? 0 : 94) : 8, s->country, 2, s->country);
	if (daily) {
		/* No window: until the client closes or the station fails.
		 * Associations come and go on this one station context.
		 */
		while (!wcn_trial_stopping(c->pdev) && !READ_ONCE(s->error))
			wait_for_completion_timeout(&s->start,
						    msecs_to_jiffies(50));
		dev_info(&c->pdev->dev, "daily station ends: stopping=%d error=%d associations=%u\n",
			 wcn_trial_stopping(c->pdev), s->error, s->assocs);
#ifdef WCN_SLEEP
		wcn_sleep_station(NULL);
#endif
	} else if (fullmac) {
		unsigned long end = jiffies + msecs_to_jiffies(94000);
		while (time_before(jiffies, end) &&
		       !wcn_trial_stopping(c->pdev) &&
		       !wait_for_completion_timeout(&s->start,
						    msecs_to_jiffies(50))) {
		}
	} else
		wait_for_completion_timeout(&s->start, msecs_to_jiffies(8000));
	wiphy_lock(w);
	s->scan_enabled = false;
	if (scan && !daily)
		ret = s->scanned ? s->scan_result : -ETIMEDOUT;
	if (fullmac)
		ret = fullmac_stop(s) ?: ret;
	wiphy_unlock(w);
	unregister_netdev(ndev);
free_net:
	free_netdev(ndev);
unreg:
	wiphy_unregister(w);
put:
	if (fullmac)
		fullmac_release(s);
	wiphy_free(w);
	if (!ret && !fullmac)
		ret = wcn_cmd(c, 4, &close, 1, &rx, &n);
	return ret;
}
