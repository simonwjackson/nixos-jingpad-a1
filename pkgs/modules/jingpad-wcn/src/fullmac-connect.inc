// SPDX-License-Identifier: GPL-2.0-only
/* Part of fullmac.c, which includes it: connect, disconnect and the keys. */
/* The CONNECT parameters the checks test, on one line (no key or SSID
 * bytes, no BSSID): WHY is the refusing check, or the accepted attempt.
 */
static void connect_log(struct station *s, const char *why,
			const struct cfg80211_connect_params *sme)
{
	const struct cfg80211_crypto_settings *c = &sme->crypto;

	dev_info_ratelimited(&s->control->pdev->dev,
		"connect %s: wpa %#x akm %d [%08x %08x] pairwise %d [%08x] group %08x mfp %d auth %d key %u ssid %zu ie %zu rsn-capab %d bssid %d/%d freq %u/%u control-port %d %04x nl80211 %d flags %#x prev %d\n",
		why, c->wpa_versions, c->n_akm_suites,
		c->n_akm_suites > 0 ? c->akm_suites[0] : 0,
		c->n_akm_suites > 1 ? c->akm_suites[1] : 0,
		c->n_ciphers_pairwise,
		c->n_ciphers_pairwise ? c->ciphers_pairwise[0] : 0,
		c->cipher_group, sme->mfp, sme->auth_type, sme->key_len,
		sme->ssid_len, sme->ie_len,
		sme->ie ? wcn_rsn_capab(sme->ie, sme->ie_len) : -1,
		!!sme->bssid, !!sme->bssid_hint,
		sme->channel ? sme->channel->center_freq : 0,
		sme->channel_hint ? sme->channel_hint->center_freq : 0,
		c->control_port, be16_to_cpu(c->control_port_ethertype),
		c->control_port_over_nl80211, sme->flags, !!sme->prev_bssid);
}
/* Daily, cdba942 cfg80211.c sprdwl_cfg80211_connect on the one station
 * context: any number of associations per open. An attempt still in
 * progress is disconnected first (the vendor's "disconnect first"); a
 * second association while connected is -EALREADY (wpa_supplicant then
 * disconnects and connects). The BSS comes from the scan cache, on any
 * registered channel that permits initiating radiation: the channel and
 * BSSID when given, else the hints (the vendor sends channel_hint and
 * bssid_hint when there is no channel or BSSID), else any BSS of the SSID.
 */
static int daily_connect(struct station *s, struct wiphy *w,
			 struct cfg80211_connect_params *sme)
{
	struct cfg80211_bss *bss;
	u8 p[2];
	int ret;

	if (s->stopping || s->error || !s->active || !s->rx_filled ||
	    memcmp(s->country, "US", 2)) {
		dev_info_ratelimited(&s->control->pdev->dev,
			"connect refused: station stopping %d error %d active %d rx-filled %d country %*ph: -EPERM\n",
			s->stopping, s->error, s->active, s->rx_filled, 2,
			s->country);
		return -EPERM;
	}
	if (s->connected) {
		dev_info_ratelimited(&s->control->pdev->dev,
			"connect refused: association %u connected, prev %d: -EALREADY\n",
			s->assocs, !!sme->prev_bssid);
		return -EALREADY;
	}
	if (s->connecting) {
		put_unaligned_le16(WLAN_REASON_DEAUTH_LEAVING, p);
		ret = command(s, 13, p, 2);
		if (ret)
			return ret;
		dev_info(&s->control->pdev->dev,
			 "association %u: attempt replaced by a new connect\n",
			 s->assocs);
		s->connecting = false;
	}
	bss = cfg80211_get_bss(w, sme->channel ?: sme->channel_hint,
			       sme->bssid ?: sme->bssid_hint,
			       sme->ssid, sme->ssid_len, IEEE80211_BSS_TYPE_ESS,
			       IEEE80211_PRIVACY_ON);
	if (!bss && !sme->channel && !sme->bssid &&
	    (sme->channel_hint || sme->bssid_hint))
		bss = cfg80211_get_bss(w, NULL, NULL, sme->ssid, sme->ssid_len,
				       IEEE80211_BSS_TYPE_ESS,
				       IEEE80211_PRIVACY_ON);
	if (!bss) {
		dev_info_ratelimited(&s->control->pdev->dev,
			"connect refused: no BSS in the cache for freq %u/%u bssid %d/%d ssid %zu: -ENOENT\n",
			sme->channel ? sme->channel->center_freq : 0,
			sme->channel_hint ? sme->channel_hint->center_freq : 0,
			!!sme->bssid, !!sme->bssid_hint, sme->ssid_len);
		return -ENOENT;
	}
	if (bss->channel->flags & (IEEE80211_CHAN_DISABLED |
				   IEEE80211_CHAN_NO_IR)) {
		dev_info_ratelimited(&s->control->pdev->dev,
			"connect refused: BSS channel %u MHz flags %#x: -EPERM\n",
			bss->channel->center_freq, bss->channel->flags);
		cfg80211_put_bss(w, bss);
		return -EPERM;
	}
	s->assoc_chan = bss->channel;
	ether_addr_copy(s->bssid, bss->bssid);
	cfg80211_put_bss(w, bss);
	/* Per-association state; the RX pool and TX buffers stay. */
	s->had_ptk = s->had_gtk = false;
	s->gtk_index = 0;
	forget_keys(s);
	spin_lock_bh(&s->dp_lock);
	s->ptk = s->gtk = false;
	memset(s->pn, 0, sizeof(s->pn));
	memset(s->pn_reset, 0, sizeof(s->pn_reset));
	memset(s->amsdu, 0, sizeof(s->amsdu));
	memset(s->rx_seq, 0, sizeof(s->rx_seq));
	for (int i = 0; i < WCN_DEFRAG_NODES; i++)
		s->defrag[i].used = false;
	datapath_link_reset(s);
	spin_unlock_bh(&s->dp_lock);
	s->local_disc = s->ba_pending = false;
	s->used = true;
	s->assocs++;
	return 0;
}
static int connect_sta(struct wiphy *w, struct net_device *dev,
		       struct cfg80211_connect_params *sme)
{
	struct station *s = wiphy_priv(w);
	const struct cfg80211_crypto_settings *c = &sme->crypto;
	const struct wcn_connect_req req = {
		.wpa_versions = c->wpa_versions,
		.n_akm = c->n_akm_suites,
		.akm0 = c->n_akm_suites ? c->akm_suites[0] : 0,
		.n_pairwise = c->n_ciphers_pairwise,
		.pairwise0 = c->n_ciphers_pairwise ? c->ciphers_pairwise[0] : 0,
		.group = c->cipher_group,
		.mfp = sme->mfp,
		.auth_type = sme->auth_type,
		.key_len = sme->key_len,
		.ssid_len = sme->ssid_len,
		.ie_len = sme->ie_len,
		.bssid_invalid = sme->bssid && !is_valid_ether_addr(sme->bssid),
		.over_nl80211 = c->control_port_over_nl80211,
	};
	const char *why = wcn_connect_refusal(&req, wcn_daily);
	struct cfg80211_bss *bss;
	u8 con[82] = {}, ies[515];
	int ret;

	BUILD_BUG_ON(WCN_SUITE_CCMP != WLAN_CIPHER_SUITE_CCMP ||
		     WCN_AKM_PSK != WLAN_AKM_SUITE_PSK ||
		     WCN_WPA_VERSION_2 != NL80211_WPA_VERSION_2 ||
		     WCN_MFP_NO != NL80211_MFP_NO ||
		     WCN_AUTH_OPEN != NL80211_AUTHTYPE_OPEN_SYSTEM ||
		     WCN_AUTH_AUTOMATIC != NL80211_AUTHTYPE_AUTOMATIC);
	if (!why && !wcn_daily && sme->channel && sme->channel != &s->chan)
		why = "channel not the trial channel";
	if (why) {
		connect_log(s, why, sme);
		return -EOPNOTSUPP;
	}
	mutex_lock(&s->lock);
	if (wcn_daily) {
		ret = daily_connect(s, w, sme);
		if (ret)
			goto out;
		connect_log(s, "accepted", sme);
		goto send;
	}
	ret = -EPERM;
	if (s->stopping || s->error || s->used || !s->scanned || !s->rx_filled ||
	    s->scan_result || memcmp(s->country, "US", 2) ||
	    s->chan.flags & (IEEE80211_CHAN_DISABLED | IEEE80211_CHAN_NO_IR)) {
		dev_info(&s->control->pdev->dev,
			 "connect refused: stopping %d error %d used %d scanned %d rx-filled %d scan %d country %*ph channel flags %#x: -EPERM\n",
			 s->stopping, s->error, s->used, s->scanned,
			 s->rx_filled, s->scan_result, 2, s->country,
			 s->chan.flags);
		goto out;
	}
	bss = cfg80211_get_bss(w, &s->chan, sme->bssid ?: sme->bssid_hint,
			       sme->ssid, sme->ssid_len, IEEE80211_BSS_TYPE_ESS,
			       IEEE80211_PRIVACY_ON);
	if (!bss) {
		dev_info(&s->control->pdev->dev,
			 "connect refused: no BSS in the cache on %u MHz bssid %d/%d ssid %zu: -ENOENT\n",
			 s->chan.center_freq, !!sme->bssid, !!sme->bssid_hint,
			 sme->ssid_len);
		ret = -ENOENT;
		goto out;
	}
	ether_addr_copy(s->bssid, bss->bssid);
	cfg80211_put_bss(w, bss);
	s->used = s->active = true;
	/* Ports 9/11 and the MH pool were posted after OPEN. */
	wcn_post(HIF(s), 1, 0);
send:
	if (sme->ie_len) {
		ies[0] = 3;
		put_unaligned_le16(sme->ie_len, ies + 1);
		memcpy(ies + 3, sme->ie, sme->ie_len);
		ret = command(s, 25, ies, 3 + sme->ie_len);
		if (ret)
			goto out;
	}
	put_unaligned_le32(NL80211_WPA_VERSION_2, con);
	ether_addr_copy(con + 4, s->bssid);
	con[10] = wcn_daily ? s->assoc_chan->hw_value : s->chan.hw_value;
	con[12] = con[13] = 0x84;
	con[14] = 0x82;
	con[17] = sme->ssid_len;
	memcpy(con + 50, sme->ssid, sme->ssid_len);
	s->connecting = true;
	ret = command(s, 10, con, sizeof(con));
	if (ret)
		s->connecting = false;
	else
		schedule_delayed_work(&s->poll, 0);
out:
	mutex_unlock(&s->lock);
	return ret;
}
static int disconnect_sta(struct wiphy *w, struct net_device *dev, u16 reason)
{
	struct station *s = wiphy_priv(w);
	u8 p[2];
	int ret = -ENOTCONN;
	mutex_lock(&s->lock);
	if (!s->stopping && !s->error && (s->connected || s->connecting)) {
		put_unaligned_le16(reason, p);
		s->local_disc = true;
		ret = command(s, 13, p, 2);
		/* Daily: cfg80211 has given up an attempt that never
		 * connected; event 129 ends it without a second report.
		 */
		if (!ret && wcn_daily && !s->connected && s->connecting) {
			dev_info(&s->control->pdev->dev,
				 "association %u: attempt disconnected locally\n",
				 s->assocs);
			s->connecting = false;
		}
	}
	mutex_unlock(&s->lock);
	return ret;
}
static int key(struct wiphy *w, int link, u8 index, bool pair, const u8 *mac,
	       struct key_params *params)
{
	struct station *s = wiphy_priv(w);
	u8 body[43] = {};
	int ret = -EINVAL;
	if (link >= 0 || index > 3 || (pair && (!mac || index)) ||
	    (params && (params->cipher != WLAN_CIPHER_SUITE_CCMP ||
			params->key_len != 16 ||
			(params->seq_len != 0 && params->seq_len != 6))))
		return -EOPNOTSUPP;
	mutex_lock(&s->lock);
	if (!s->connected || s->stopping || s->error ||
	    (pair && !ether_addr_equal(mac, s->bssid)))
		goto out;
	/* One association; no reinstallation or rekey with a reset receive PN.
	 * Daily, cdba942 cfg80211.c sprdwl_cfg80211_add_key: a new key for an
	 * index that has one (PTK rekey, GTK rekey) is a plain ADD that the
	 * firmware replaces; the receive PN rebases per reorder.c reset_pn.
	 * The same key bytes again change nothing (no PN reset by a replayed
	 * handshake message).
	 */
	if (wcn_daily && params) {
		const u8 *have = pair ? (s->had_ptk ? s->ptk_key : NULL) :
				 (s->gtk_have & BIT(index) ? s->gtk_key[index] : NULL);
		if (have && wcn_key_equal(have, params->key)) {
			s->key_same++;
			dev_info(&s->control->pdev->dev,
				 "%s key index %u: same key again, kept\n",
				 pair ? "pairwise" : "group", index);
			ret = 0;
			goto out;
		}
	} else if (params && (pair ? s->had_ptk : s->had_gtk)) {
		ret = -EALREADY;
		goto out;
	}
	/* ndo_start_xmit only queues. Do not let PTK install overtake an
	 * already queued EAPOL reply as the 2-ms worker did. Daily,
	 * EAPOL waits in the command-path queue.
	 */
	if (params && pair) {
		struct sk_buff_head *q = wcn_daily ? &s->cmd_queue : &s->queue;
		struct sk_buff *skb, *eap = NULL;

		spin_lock_bh(&q->lock);
		skb_queue_walk(q, skb) {
			if (skb->protocol == htons(ETH_P_PAE)) {
				eap = skb;
				__skb_unlink(eap, q);
				break;
			}
		}
		spin_unlock_bh(&q->lock);
		if (eap) {
			ret = wcn_daily ? send_cmd_frame(s, eap) :
			      wcn_tx_out(&s->txp) >= STAGE5_TX_SLOTS ? -ENOBUFS :
			      transmit(s, eap);
			dev_kfree_skb(eap);
			if (ret)
				goto out;
			dev_info(&s->control->pdev->dev, "queued EAPOL before PTK\n");
		}
	}
	body[0] = params ? 3 : 4;
	body[1] = index;
	body[2] = pair;
	if (mac)
		ether_addr_copy(body + 3, mac);
	if (params) {
		if (params->seq_len)
			memcpy(body + 9, params->seq, 6);
		body[25] = 4;
		body[26] = 16;
		memcpy(body + 27, params->key, 16);
	}
	ret = command(s, 14, body, params ? sizeof(body) : 9);
	if (!ret) {
		bool rekey = params && wcn_daily &&
			     (pair ? s->had_ptk : s->had_gtk);

		/* The receive state NAPI reads changes under dp_lock. */
		spin_lock_bh(&s->dp_lock);
		if (pair)
			s->ptk = !!params;
		else
			s->gtk = !!params;
		if (params) {
			int i;
			u64 seq = get_unaligned_le32(body + 9) |
				  (u64)get_unaligned_le16(body + 13) << 32;

			for (i = 0; i < 16; i++) {
				if (rekey)
					s->pn_reset[!pair][i] = true;
				else
					s->pn[!pair][i] = seq;
				s->amsdu[!pair][i].open = false;
			}
			for (i = 0; i < WCN_DEFRAG_NODES; i++)
				if (s->defrag[i].group == !pair)
					s->defrag[i].used = false;
		}
		spin_unlock_bh(&s->dp_lock);
		if (params) {
			if (rekey && pair)
				dev_info(&s->control->pdev->dev, "association %u: PTK rekey %u\n",
					 s->assocs, ++s->ptk_rekeys);
			else if (rekey)
				dev_info(&s->control->pdev->dev, "association %u: GTK rekey %u, index %u\n",
					 s->assocs, ++s->gtk_rekeys, index);
			if (wcn_daily && pair)
				memcpy(s->ptk_key, params->key, 16);
			else if (wcn_daily) {
				memcpy(s->gtk_key[index], params->key, 16);
				s->gtk_have |= BIT(index);
			}
			if (pair)
				s->had_ptk = true;
			else {
				s->had_gtk = true;
				s->gtk_index = index;
			}
		} else if (wcn_daily && pair) {
			/* Deleted: the next ADD is a first install again. */
			memzero_explicit(s->ptk_key, sizeof(s->ptk_key));
			s->had_ptk = false;
		} else if (wcn_daily) {
			memzero_explicit(s->gtk_key[index], sizeof(s->gtk_key[index]));
			s->gtk_have &= ~BIT(index);
			s->had_gtk = !!s->gtk_have;
		}
	}
out:
	memzero_explicit(body, sizeof(body));
	mutex_unlock(&s->lock);
	return ret;
}
static int add_key(struct wiphy *w, struct wireless_dev *wd, int link, u8 index,
		   bool pair, const u8 *mac, struct key_params *p)
{
	return key(w, link, index, pair, mac, p);
}
static int del_key(struct wiphy *w, struct wireless_dev *wd, int link, u8 index,
		   bool pair, const u8 *mac)
{
	return key(w, link, index, pair, mac, NULL);
}
static int set_default_key(struct wiphy *w, struct net_device *dev, int link,
			   u8 index, bool unicast, bool multicast)
{
	struct station *s = wiphy_priv(w);
	u8 body[] = { 2, index };
	int ret = -EINVAL;
	mutex_lock(&s->lock);
	if (link < 0 && !s->stopping && !s->error && s->connected && s->gtk &&
	    index == s->gtk_index)
		ret = command(s, 14, body, sizeof(body));
	mutex_unlock(&s->lock);
	return ret;
}
const struct cfg80211_ops fullmac_ops = { .scan = station_scan,
					  .connect = connect_sta,
					  .disconnect = disconnect_sta,
					  .add_key = add_key,
					  .set_default_key = set_default_key,
					  .del_key = del_key };
