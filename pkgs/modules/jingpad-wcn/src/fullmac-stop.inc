// SPDX-License-Identifier: GPL-2.0-only
/* Part of fullmac.c, which includes it: the scan, the end of a station, and sleep. */
/* Daily, cdba942 cfg80211.c sprdwl_cfg80211_scan: SET_REGDOM when the
 * country changed (the vendor sends it from its regulatory notifier),
 * then SCAN; the request completes on event 130 or after
 * SPRDWL_SCAN_TIMEOUT_MS (10 s), never inside this callback. Channels
 * that do not permit initiating radiation are left out: this firmware
 * encodes a passive and an active scan identically. Unlike the vendor,
 * the supplicant's probe IEs are not sent: cmd 25 type 1 never ran on
 * the tablet, and a wildcard scan finds the stored AP without them. The SSID
 * list (directed scans) is the vendor's (station-rx.h wcn_scan_ssid_list):
 * channels, reserved, LE16 list length, the list, LE16 5 GHz count, the
 * 5 GHz channels.
 */
int fullmac_daily_scan(struct station *s, struct cfg80211_scan_request *r)
{
	u8 scan[10 + WCN_SCAN_SSIDS * 33 + 2 + 2 * ARRAY_SIZE(s->wide)] = {};
	u8 rule[8 + 3 * 28];
	unsigned int nhigh = 0, skipped = 0, i;
	u32 channels = 0;
	u16 channel_5g[ARRAY_SIZE(s->wide)];
	size_t payload;
	u32 state;
	int ret, rules, list;

	BUILD_BUG_ON(sizeof(struct wcn_ssid) != sizeof(struct cfg80211_ssid) ||
		     offsetof(struct wcn_ssid, ssid_len) !=
		     offsetof(struct cfg80211_ssid, ssid_len));
	mutex_lock(&s->lock);
	ret = -EBUSY;
	if (s->stopping || s->error || !s->active || s->scan_req) {
		dev_info_ratelimited(&s->control->pdev->dev,
			"scan refused: stopping %d error %d active %d pending %d: -EBUSY\n",
			s->stopping, s->error, s->active, !!s->scan_req);
		goto out;
	}
	for (i = 0; i < r->n_channels; i++) {
		struct ieee80211_channel *ch = r->channels[i];

		if (ch->flags & (IEEE80211_CHAN_DISABLED | IEEE80211_CHAN_NO_IR |
				 IEEE80211_CHAN_RADAR)) {
			skipped++;
		} else if (ch->band == NL80211_BAND_2GHZ && ch->hw_value >= 1 &&
			   ch->hw_value <= 14) {
			channels |= BIT(ch->hw_value - 1);
		} else if (ch->band == NL80211_BAND_5GHZ &&
			   nhigh < ARRAY_SIZE(channel_5g)) {
			channel_5g[nhigh++] = ch->hw_value;
		} else {
			skipped++;
		}
	}
	ret = -EPERM;
	if (!channels && !nhigh) {
		dev_info_ratelimited(&s->control->pdev->dev,
			"scan refused: no channel that permits initiating radiation, %u of %u left out: -EPERM\n",
			skipped, r->n_channels);
		goto out;
	}
	list = wcn_scan_ssid_list(scan + 10, WCN_SCAN_SSIDS * 33,
				  (const struct wcn_ssid *)r->ssids, r->n_ssids);
	if (list < 0) {
		dev_info_ratelimited(&s->control->pdev->dev,
			"scan refused: SSID list of %d SSIDs: %d\n",
			r->n_ssids, list);
		ret = list;
		goto out;
	}
	put_unaligned_le32(channels, scan);
	put_unaligned_le16(list, scan + 8);
	put_unaligned_le16(nhigh, scan + 10 + list);
	for (i = 0; i < nhigh; i++)
		put_unaligned_le16(channel_5g[i], scan + 12 + list + 2 * i);
	if (memcmp(s->regdom, s->country, 2)) {
		rules = station_regdom_rule(s, rule, sizeof(rule));
		if (rules < 0) {
			ret = rules;
			goto out;
		}
		ret = command_ctx(s, 0, 2, rule, 8 + 28 * rules, NULL, NULL, NULL,
			  0);
		if (ret)
			goto out;
		memcpy(s->regdom, s->country, 2);
		dev_info(&s->control->pdev->dev, "SET_REGDOM %.2s: %d rules\n",
			 s->regdom, rules);
	}
	s->scan_req = r;
	s->scan_frames = 0;
	s->scan_deadline = jiffies + msecs_to_jiffies(10000);
	s->scanned = true;
	s->scans++;
	dev_info(&s->control->pdev->dev,
		 "scan %u requested: bitmap %x, %u 5 GHz channels, %u left out, %d SSIDs (%d list bytes)%s\n",
		 s->scans, channels, nhigh, skipped, r->n_ssids, list,
		 s->connected ? ", connected" : "");
	ret = command_ctx(s, CTX(s), 11, scan, 12 + list + 2 * nhigh,
			  &payload, &state, NULL, 0);
	/* SCAN v3 returns a header-only ACK; a state, when present, is
	 * zero. A nonzero state refuses this scan only.
	 */
	if (!ret && payload && (payload != sizeof(__le32) || state)) {
		dev_info(&s->control->pdev->dev, "scan %u refused: payload %zu state %u\n",
			 s->scans, payload, state);
		ret = -EIO;
	}
	if (ret == -EREMOTEIO)
		dev_info(&s->control->pdev->dev,
			 "scan %u refused: firmware status, %d SSIDs: -EREMOTEIO\n",
			 s->scans, r->n_ssids);
	if (ret && s->scan_req == r) {
		/* Not reported: cfg80211 ends a request that failed. */
		s->scan_req = NULL;
		s->scans_aborted++;
	} else if (ret) {
		/* Event 130 already reported it; the station failure stands. */
		ret = 0;
	}
out:
	mutex_unlock(&s->lock);
	return ret;
}
int fullmac_stop(struct station *s)
{
	unsigned int owned = 0;
	int ret, i;
	u8 mode = 1;
	mutex_lock(&s->lock);
	s->stopping = true;
	mutex_unlock(&s->lock);
	if (wcn_daily)
		wcn_port_notify(HIF(s), 1, NULL, NULL);
	cancel_delayed_work_sync(&s->poll);
	netif_tx_disable(s->wdev.netdev);
	skb_queue_purge(&s->queue);
	skb_queue_purge(&s->cmd_queue);
	mutex_lock(&s->lock);
	/* Daily, cdba942 cfg80211.c sprdwl_uninit_fw: no refill and no new
	 * TX, then wait while a push or TX buffers are out (NAPI reads the
	 * data ports, port 1 is read here), then CLOSE.
	 */
	if (wcn_daily && !s->error && s->active) {
		netif_carrier_off(s->wdev.netdev);
		datapath_drain(s);
		port1_drain(s, 64);
	}
	for (i = 0; i < 3; i++)
		dev_info(&s->control->pdev->dev, "DHCP %s D/O/R/A=%u/%u/%u/%u\n",
			 ((const char *[]) {"tx", "rx-pre", "rx-post"})[i],
			 s->dhcp[i][1], s->dhcp[i][2], s->dhcp[i][3], s->dhcp[i][5]);
	if (wcn_tx_out(&s->txp))
		wcn_txc_snapshot(HIF(s));
	dev_info(&s->control->pdev->dev, "TX posted=%u returned=%u out=%u\n",
		 s->tx_posts, s->tx_returns, wcn_tx_out(&s->txp));
	dev_info(&s->control->pdev->dev,
		 "RX inline=%u mh=%u delivered=%u drop state/cipher/pn/frag=%u/%u/%u/%u\n",
		 s->rx_inline, s->rx_mh, s->rx_delivered, s->rx_drop_state,
		 s->rx_drop_cipher, s->rx_drop_pn, s->rx_drop_frag);
	dev_info(&s->control->pdev->dev,
		 "RX unicast/group=%u/%u inline type2/type3=%u/%u ARP tx/rx=%u/%u\n",
		 s->rx_cast[0], s->rx_cast[1], s->rx_type[0], s->rx_type[1],
		 s->arp_tx, s->arp_rx);
	dev_info(&s->control->pdev->dev,
		 "RX A-MSDU subframes=%u joined=%u fragments=%u reassembled=%u mismatched replies=%u resume bit=%u wait events dropped=%u\n",
		 s->rx_amsdu, s->rx_amsdu_joined, s->rx_frags, s->rx_defrag,
		 s->reply_mismatch, s->resume_bit, s->wait_dropped);
	dev_info(&s->control->pdev->dev,
		 "RX PN drops=%u: same PN %u, older seq %u, lower PN seq not older %u\n",
		 s->rx_drop_pn, s->rx_pn_kind[WCN_PN_SAME],
		 s->rx_pn_kind[WCN_PN_OLDER], s->rx_pn_kind[WCN_PN_OTHER]);
	dev_info(&s->control->pdev->dev,
		 "BA events 0..7=%u/%u/%u/%u/%u/%u/%u/%u accepted=%u declined=%u\n",
		 s->ba_events[0], s->ba_events[1], s->ba_events[2],
		 s->ba_events[3], s->ba_events[4], s->ba_events[5],
		 s->ba_events[6], s->ba_events[7], s->ba_accepted,
		 s->ba_declined);
	if (wcn_daily) {
		dev_info(&s->control->pdev->dev,
			 "TX BA: ADDBA_REQ sent=%u accepted=%u failed=%u, TIDs asked or in a session %#x, IP %d HT %d; LUT events=%u ignored=%u\n",
			 s->addba_sent, s->addba_ok, s->addba_failed,
			 s->txba.done, s->txba.ip, s->txba.ht, s->lut_events,
			 s->lut_ignored);
		dev_info(&s->control->pdev->dev,
			 "daily: associations=%u ended=%u scans=%u aborted=%u stray=%u PTK/GTK rekeys=%u/%u same-key=%u TX queue stops=%u\n",
			 s->assocs, s->link_ends, s->scans, s->scans_aborted,
			 s->scan_stray, s->ptk_rekeys, s->gtk_rekeys,
			 s->key_same, s->tx_stops);
		dev_info(&s->control->pdev->dev,
			 "data path: polls=%u ready without IRQ ch10/9/11=%u/%u/%u pushes=%u lists=%u slow=%u longest=%u ms MH waits=%u TX stale=%u watchdog=%u TX_DATA=%u events deferred/dropped=%u/%u\n",
			 s->dp_polls, s->dp_no_irq[2], s->dp_no_irq[3],
			 s->dp_no_irq[4], s->pushes_done, s->push_lists,
			 s->push_slow, s->push_longest_ms, s->mh_waits,
			 s->tx_stale, s->tx_timeouts, s->cmd_frames,
			 s->dp_events_deferred, s->dp_events_dropped);
		dev_info(&s->control->pdev->dev,
			 "RX reorder: late or duplicate=%u timeouts=%u sessions given up=%u\n",
			 s->ro_late, s->ro_timeouts, s->ro_gave_up);
		dev_info(&s->control->pdev->dev,
			 "RX path: polls on CPU 0..7=%u/%u/%u/%u/%u/%u/%u/%u messages=%u most ready ch9/11=%u/%u of 100 MSDUs=%llu time in RX ports/GRO/polls=%llu/%llu/%llu ms, RX ports and GRO per MSDU %llu/%llu ns\n",
			 s->dp_cpu_polls[0], s->dp_cpu_polls[1],
			 s->dp_cpu_polls[2], s->dp_cpu_polls[3],
			 s->dp_cpu_polls[4], s->dp_cpu_polls[5],
			 s->dp_cpu_polls[6], s->dp_cpu_polls[7], s->dp_rx_msgs,
			 s->dp_ready_max[0], s->dp_ready_max[1],
			 s->dp_rx_msdus,
			 div64_u64(s->dp_rx_ns, NSEC_PER_MSEC),
			 div64_u64(s->dp_gro_ns, NSEC_PER_MSEC),
			 div64_u64(s->dp_poll_ns, NSEC_PER_MSEC),
			 div64_u64(s->dp_rx_ns, s->dp_rx_msdus ?: 1),
			 div64_u64(s->dp_gro_ns, s->dp_rx_msdus ?: 1));
	}
	/* Daily: the station ends with the client, not with an association;
	 * only its own failure is a result.
	 */
	ret = wcn_daily ? s->error : s->error ?:
			 ((!s->local_disc || s->connected || s->connecting ||
			   !s->had_ptk || !s->had_gtk || !s->tx_returns ||
			   s->tx_posts != s->tx_returns || !s->eap_rx || !s->eap_tx ||
			   wcn_tx_out(&s->txp)) ?
				  -ENOLINK :
				  0);
	for (i = 0; i < WCN_WORDS(RX_SLOTS); i++)
		owned += hweight64(s->rx_posted[i]);
	dev_info(&s->control->pdev->dev,
		 "RX MH lists=%u addresses=%u returned=%u owned=%u pending=%u free/request/flush=%u/%u/%u\n",
		 s->rx_lists, s->rx_addrs, s->rx_returns, owned,
		 s->rx_npending, s->rx_free, s->rx_request, s->rx_flush);
	for (i = 0; i < 3; i++)
		dev_info(&s->control->pdev->dev,
			 "port %u msgs type0..7=%u/%u/%u/%u/%u/%u/%u/%u rx-return=%u\n",
			 (const unsigned int[]){ 7, 9, 11 }[i],
			 s->port_msgs[i][0], s->port_msgs[i][1],
			 s->port_msgs[i][2], s->port_msgs[i][3],
			 s->port_msgs[i][4], s->port_msgs[i][5],
			 s->port_msgs[i][6], s->port_msgs[i][7],
			 s->port_msgs[i][8]);
	if (!s->error && s->active) {
		int close = command(s, 4, &mode, 1);
		if (close)
			ret = close;
	} else if (!s->error && s->rx_filled) {
		/* No CONNECT, so port 7 is not posted: use the exchange path. */
		const u8 *rx;
		size_t n;
		int close = wcn_cmd(s->control, 4, &mode, 1, &rx, &n);
		if (close)
			ret = close;
	}
	/* NAPI ran through CLOSE; now it stops (daily). */
	if (wcn_daily)
		datapath_close(s);
	dev_info(
		&s->control->pdev->dev,
		"stage 5: PTK/GTK %d/%d EAPOL tx/rx %u/%u TXC %u RX refills %u pending TX %u\n",
		s->had_ptk, s->had_gtk, s->eap_tx, s->eap_rx, s->tx_returns,
		s->rx_returns, wcn_tx_out(&s->txp));
	if (s->scan_req)
		scan_finish(s, true, -2);
	link_down(s, WLAN_REASON_DEAUTH_LEAVING, true);
	/* Daily: what port 1 still holds after CLOSE (or after a station
	 * failure, which sends no CLOSE) is discarded, so nothing of this
	 * open waits there.
	 */
	if (wcn_daily && s->active) {
		int n, k = 0;

		while (k < 64 && (n = wcn_reap(HIF(s), 1, false)) >= 0) {
			k++;
			wcn_post(HIF(s), 1, 0);
		}
		s->close_discarded = k;
		dev_info(&s->control->pdev->dev,
			 "close: %d port 1 messages discarded\n", k);
	}
	mutex_unlock(&s->lock);
	if (wcn_daily)
		cancel_delayed_work_sync(&s->poll);
	return ret;
}
#ifdef WCN_SLEEP
/* Sleep build (WCN_SLEEP): the WLAN half of the
 * vendor's PCIe suspend, cdba942 if_sc2355.c sprdwl_suspend_resume_handle
 * (the power_notify of the command port, called by sprdwcn pcie.c
 * sprd_ep_suspend before the eDMA pause). Suspend: no new TX
 * (netif_device_detach, the close's no-refill rule), the TX buffers back
 * (the vendor refuses with -EBUSY while a TX queue is not empty; this
 * waits up to 300 ms first, datapath_drain), port 1 read, then
 * WIFI_CMD_POWER_SAVE sub_type SPRDWL_SUSPEND_RESUME value 0; then the
 * worker and NAPI stop. Resume: NAPI and the worker run again, then
 * POWER_SAVE value 1; the vendor sends TX again on WIFI_EVENT_SUSPEND_RESUME
 * (status 1), this sends at once (the event is logged as an ignored event).
 * The association: this wiphy has no WoWLAN, so 7.3.6 wiphy_suspend runs
 * cfg80211_leave_all (DISCONNECT, command 13) before this hook. The
 * vendor's wiphy offers WoWLAN (cfg80211.c sprdwl_wowlan_support) but
 * keeps the link only with a wowlan_config from user space, which
 * NetworkManager does not set: its suspend disconnects as well. The hook
 * reads port 1 for up to 1 s until the link has ended (event 129), so
 * POWER_SAVE goes to a station without a link, and NetworkManager
 * connects again after the resume. Events during the POWER_SAVE wait
 * (the resume bit, station-rx.h) are handled as in any command wait.
 * Without firmware API 5 no command is sent. A refused command is a
 * refused suspend; a station that ends (any failure) lets the suspend go
 * on.
 */
static unsigned int sleep_link_wait(struct station *s)
{
	unsigned long start = jiffies, end = start + msecs_to_jiffies(1000);

	while ((s->connected || s->connecting) && !s->error &&
	       time_before(jiffies, end)) {
		if (port1_drain(s, 64) < 0)
			break;
		if (s->connected || s->connecting)
			usleep_range(2000, 4000);
	}
	return jiffies_to_msecs(jiffies - start);
}
int wcn_station_sleep(void *station, bool suspend)
{
	struct station *s = station;
	struct net_device *ndev = s->wdev.netdev;
	u8 body[2] = { WCN_PS_SUSPEND_RESUME, !suspend };
	bool cmd = s->control->api[WCN_CMD_POWER_SAVE] >= 1;
	unsigned int link_ms = 0;
	int ret = 0;

	if (!suspend) {
		if (!s->asleep)
			return 0;
		s->asleep = false;
		napi_enable(&s->napi);
		WRITE_ONCE(s->napi_on, true);
		mutex_lock(&s->lock);
		spin_lock_bh(&s->dp_lock);
		s->closing = false;
		spin_unlock_bh(&s->dp_lock);
		if (cmd && !s->stopping && !s->error)
			ret = command(s, WCN_CMD_POWER_SAVE, body, sizeof(body));
		mutex_unlock(&s->lock);
		wcn_port_notify(HIF(s), 1, port1_notify, s);
		schedule_delayed_work(&s->poll, 0);
		local_bh_disable();
		napi_schedule(&s->napi);
		local_bh_enable();
		netif_device_attach(ndev);
		dev_info(&s->control->pdev->dev, "sleep: station resumed, POWER_SAVE resume %s %d\n",
			 cmd ? "sent" : "not sent (API 5 = 0)", ret);
		return ret;
	}
	mutex_lock(&s->lock);
	if (s->stopping || s->error || !s->active || !READ_ONCE(s->napi_on)) {
		mutex_unlock(&s->lock);
		return 0;
	}
	netif_device_detach(ndev);
	datapath_drain(s);
	if (s->txp.pushes || wcn_tx_out(&s->txp)) {
		ret = -EBUSY;
	} else if (port1_drain(s, 64) < 0) {
		ret = s->error ?: -EIO;
	} else {
		link_ms = sleep_link_wait(s);
		if (cmd && !s->error)
			ret = command(s, WCN_CMD_POWER_SAVE, body, sizeof(body));
	}
	if (s->error) {
		/* The station ended; its worker stops by itself. */
		mutex_unlock(&s->lock);
		dev_info(&s->control->pdev->dev, "sleep: station ended before the suspend: %d\n",
			 s->error);
		return 0;
	}
	if (ret) {
		spin_lock_bh(&s->dp_lock);
		s->closing = false;
		spin_unlock_bh(&s->dp_lock);
		mutex_unlock(&s->lock);
		netif_device_attach(ndev);
		dev_info(&s->control->pdev->dev,
			 "sleep: station refuses the suspend: %d (TX buffers out %u, pushes %u)\n",
			 ret, wcn_tx_out(&s->txp), s->txp.pushes);
		return ret;
	}
	s->asleep = true;
	mutex_unlock(&s->lock);
	wcn_port_notify(HIF(s), 1, NULL, NULL);
	cancel_delayed_work_sync(&s->poll);
	if (READ_ONCE(s->napi_on)) {
		WRITE_ONCE(s->napi_on, false);
		napi_disable(&s->napi);
	}
	dev_info(&s->control->pdev->dev, "sleep: station stopped, POWER_SAVE suspend %s; link %s after %u ms, associations %u, resume bit %u, wait events dropped %u\n",
		 cmd ? "sent" : "not sent (API 5 = 0)",
		 s->connected ? "up" : s->connecting ? "connecting" : "down",
		 link_ms, s->assocs, s->resume_bit, s->wait_dropped);
	return 0;
}
#endif
