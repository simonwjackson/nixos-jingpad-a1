/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ROC1_AUDIO_IPC_H
#define ROC1_AUDIO_IPC_H

#include <linux/io.h>
#include <linux/completion.h>
#include <linux/mailbox_client.h>

/* One caller at a time, after controlled cold boot, no other ring consumer.
 * cmd maps 0x87780000 (1 KiB); ring maps 0x87780400 (0xa10 bytes).
 * Core 5 TX and reply waits have finite deadlines. Discard the session on
 * any error; never replay a command whose doorbell/ACK may be in flight.
 */
struct roc1_audio_ipc {
	void __iomem *cmd;
	void __iomem *ring;
	struct mbox_client client;
	struct mbox_chan *chan;
	struct completion rx;
	u32 tx_words[2];
	unsigned int reply_ms;	/* 0: 100 ms. One wait per command, no retry. */
	unsigned int skipped;	/* DSP log/PCM and trigger records passed over */
	unsigned int boot_ok;	/* later BOOT_OK records discarded */
	unsigned int discarded;	/* other records the vendor drops unread */
	bool ready;
	bool failed;
};

/* AMSG channel and VBC_CTL commands, UBports audio-smsg.h / vbc-phy-v4.h */
#define ROC1_AMSG_VBC_CTL		0
#define ROC1_AMSG_DSP_ASSERT_CTL	2
#define ROC1_AGDSP_ASSERT		0x25
#define ROC1_AMSG_DSP_PCM		3
#define ROC1_AMSG_DSP_LOG		4
#define ROC1_AMSG_DSP_BTHAL		11
#define ROC1_AMSG_CH_NR			12
#define ROC1_AGDSP_BOOT_OK		0xbeee
#define ROC1_VBC_FUNC_STARTUP		4
#define ROC1_VBC_FUNC_SHUTDOWN		5
#define ROC1_VBC_FUNC_HW_TRIGGER	7

/* Zero-initialized session. Open only with DSP held in reset and cleared rings.
 * Keep session storage alive until controller IRQs are quiesced at shutdown.
 */
int roc1_audio_open(struct roc1_audio_ipc *ipc, struct device *dev);
/* Consume BOOT_OK in RX slot 0. Returns the records queued behind it. */
int roc1_audio_boot_reply(struct roc1_audio_ipc *ipc);
int roc1_audio_cmd(struct roc1_audio_ipc *ipc, u16 channel, u16 command,
		   u32 scene, u32 stream, const void *param, size_t len);
/* aud_send_cmd_no_wait: one record and doorbell, no reply expected. */
int roc1_audio_notify(struct roc1_audio_ipc *ipc, u16 channel, u16 command,
		      u32 p0, u32 p1, u32 p2, u32 p3);
void roc1_audio_close(struct roc1_audio_ipc *ipc);
struct regmap;
int roc1_audio_first_wake(struct roc1_audio_ipc *ipc, struct regmap *aon,
			  struct regmap *pmu);
/* Drop the single AP access reference taken by first_wake. */
int roc1_audio_access_release(struct roc1_audio_ipc *ipc, struct regmap *aon);
#endif
