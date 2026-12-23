/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef JP_TRANSPORT_H
#define JP_TRANSPORT_H
#include <linux/pci.h>
#define WCN_TX_MAX 1596
#define WCN_RX_MAX 1092
/* station.c, module parameter daily. */
extern bool wcn_daily;
/* Daily port 2 address lists: buffers in the arena, and the addresses one
 * TX list holds (cdba942 if_sc2355.c sprdwl_intf_tx_list PCIE_TX_NUM).
 */
#define WCN_LISTS 32
#define WCN_LIST_BYTES 512
#define WCN_LIST_ADDRS 96
struct wcn_transport;
u8 *wcn_buf(struct wcn_transport *t, int i);
u8 *wcn_packet(struct wcn_transport *t, bool rx, int slot, u64 *addr);
u8 *wcn_list(struct wcn_transport *t, unsigned int k);
/* Daily rings on ports 2 to 4 (transport.c). */
void wcn_ring_start(struct wcn_transport *t, int i, void (*notify)(void *arg),
		    void *arg);
void wcn_ring_stop(struct wcn_transport *t, int i);
void wcn_port_notify(struct wcn_transport *t, int i, void (*notify)(void *arg),
		     void *arg);
unsigned int wcn_ring_posted(struct wcn_transport *t, int i);
unsigned int wcn_ring_room(struct wcn_transport *t, int i);
int wcn_irq_count(struct wcn_transport *t, int i);
int wcn_ring_ready(struct wcn_transport *t, int i);
unsigned int wcn_ring_take(struct wcn_transport *t, int i, unsigned int *len);
u8 *wcn_ring_buf(struct wcn_transport *t, int i, unsigned int slot);
int wcn_ring_rx_post(struct wcn_transport *t, int i, unsigned int n);
int wcn_ring_tx_post(struct wcn_transport *t, int i, const unsigned char *list,
		     const unsigned short *len, unsigned int n);
void wcn_ring_log(struct wcn_transport *t, int i, const char *what);
void wcn_post(struct wcn_transport *t, int i, size_t len);
void wcn_txc_snapshot(struct wcn_transport *t);
int wcn_reap(struct wcn_transport *t, int i, bool wait);
/* A wait of up to MS ms without the MSI timeout line (-ETIMEDOUT). */
int wcn_reap_within(struct wcn_transport *t, int i, unsigned int ms);
bool wcn_trial_stopping(struct pci_dev *p);
int wcn_edma_reset(void __iomem *regs);
int wcn_control_run(struct pci_dev *p, void __iomem *regs, void __iomem *atu,
		    unsigned int stage);
int wcn_exchange(struct wcn_transport *t, const u8 *tx, size_t len,
		 const u8 **rx, size_t *received);
int wcn_rx_discard(struct wcn_transport *t, unsigned int ms, unsigned int max);
int wcn_shared_probe(struct pci_dev *p, void __iomem *regs, void __iomem *atu);
void wcn_shared_remove(struct pci_dev *p);
bool wcn_shared_stopping(struct pci_dev *p, bool bt);
bool wcn_bt_stopping(struct pci_dev *p, struct wcn_transport *t);
int wcn_bt_adapter(struct pci_dev *p, struct wcn_transport *t);
void wcn_bt_rx_notify(struct wcn_transport *t, struct workqueue_struct *wq,
		      struct work_struct *work);
int wcn_bt_pause(struct wcn_transport *t, bool pause);
int wcn_bt_trial(struct pci_dev *p, struct wcn_transport *t);
int wcn_commands(struct pci_dev *p, struct wcn_transport *t, unsigned int stage);
#ifdef WCN_SLEEP
/* The sleep build (WCN_SLEEP). shared.inc: the
 * station that sleeps with the owner (NULL when it ends), the owner's
 * suspend and resume. fullmac.c: the station's half (a struct station).
 */
void wcn_sleep_station(void *station);
int wcn_shared_suspend(struct pci_dev *p, bool d3hot);
int wcn_shared_resume(struct pci_dev *p);
int wcn_station_sleep(void *station, bool suspend);
#endif
#endif
