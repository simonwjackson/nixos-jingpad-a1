/* SPDX-License-Identifier: GPL-2.0-only */
#include "transport.h"
struct control {
	struct pci_dev *pdev;
	struct wcn_transport *transport;
	u32 stamp;
	u8 ctx, api[256];
};
/* 4.14 sprdwl cmdevt.h WIFI_EVENT_COEX_BT_ON_OFF. */
#define WCN_EVENT_COEX_BT 0x90
int wcn_cmd(struct control *c, u8 id, const void *data, size_t size,
	    const u8 **reply, size_t *reply_size);
int wcn_station(struct control *c, const u8 *mac, unsigned int stage);
