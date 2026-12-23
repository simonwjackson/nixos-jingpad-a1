// SPDX-License-Identifier: GPL-2.0-only
/* Single outstanding parameter command (UBports audio-sipc.c/audio-smsg.c).
 * This is the VBC command ring, NOT the agdsp-access SIPC channel 0x82.
 */
#include <linux/jiffies.h>
#include <linux/regmap.h>
#include "roc1-audio-ipc.h"

struct aud_msg {
	__le16 command;
	__le16 channel;
	__le32 param[4];
};

#define SLOTS	64
#define HALF	(SLOTS * sizeof(struct aud_msg))
#define TX_RD	(2 * HALF)
#define TX_WR	(TX_RD + 4)
#define RX_RD	(TX_WR + 4)
#define RX_WR	(RX_RD + 4)

static_assert(sizeof(struct aud_msg) == 20);
static_assert(RX_WR + 4 == 0xa10);

/* The vendor outbox ISR treats the mail as a doorbell, not the reply. */
static void roc1_audio_rx(struct mbox_client *cl, void *data)
{
	struct roc1_audio_ipc *ipc = container_of(cl, struct roc1_audio_ipc, client);

	complete(&ipc->rx);
}

/* Bind core 5 while the DSP is still held in reset with cleared rings.
 * Vendor audio_sipc_probe registers its core 5 handler at boot, long
 * before audiocp_boot start releases the DSP. The ROC1 outbox IRQ is
 * live after kexec, so a doorbell that arrives with no client is dropped.
 */
int roc1_audio_open(struct roc1_audio_ipc *ipc, struct device *dev)
{
	struct of_phandle_args args;
	int ret;

	if (ipc->chan || ipc->failed || !ipc->ring || !ipc->cmd ||
	    readl(ipc->ring + TX_RD) || readl(ipc->ring + TX_WR) ||
	    readl(ipc->ring + RX_RD) || readl(ipc->ring + RX_WR))
		return -EINVAL;
	ret = of_parse_phandle_with_args(dev->of_node, "mboxes", "#mbox-cells", 0, &args);
	if (ret)
		return ret;
	of_node_put(args.np);
	if (args.args_count != 1 || args.args[0] != 5)
		return -EINVAL;
	init_completion(&ipc->rx);
	ipc->client.dev = dev;
	ipc->client.tx_block = true;
	ipc->client.tx_tout = 100;
	ipc->client.rx_callback = roc1_audio_rx;
	ipc->chan = mbox_request_channel(&ipc->client, 0);
	if (IS_ERR(ipc->chan)) {
		ret = PTR_ERR(ipc->chan);
		ipc->chan = NULL;
		return ret;
	}
	return 0;
}

/* After the cold release. Vendor aud_smsg_irq_handler takes BOOT_OK from
 * the ring on the core 5 doorbell and keeps reading: later records go to
 * their channel caches. Here BOOT_OK must be the first record. Records
 * behind it stay queued in the ring for take_reply, which discards what
 * the vendor discards, passes over the DSP's log and PCM notices and stops
 * on anything else.
 * Returns the number of records still queued, or a negative error.
 */
int roc1_audio_boot_reply(struct roc1_audio_ipc *ipc)
{
	struct aud_msg msg;
	u32 wr;

	if (IS_ERR_OR_NULL(ipc->chan) || ipc->ready || ipc->failed)
		return -EINVAL;
	ipc->failed = true;
	if (!wait_for_completion_timeout(&ipc->rx, msecs_to_jiffies(100)))
		return -ETIMEDOUT;
	wr = readl(ipc->ring + RX_WR);
	if (!wr || wr > SLOTS || readl(ipc->ring + RX_RD))
		return -EPROTO;
	memcpy_fromio(&msg, ipc->ring + HALF, sizeof(msg));
	if (msg.command != cpu_to_le16(0xbeee) || msg.channel != msg.command ||
	    msg.param[0] != cpu_to_le32(0xbeee))
		return -EPROTO;
	reinit_completion(&ipc->rx);
	writel(1, ipc->ring + RX_RD);
	ipc->ready = true;
	ipc->failed = false;
	return wr - 1;
}

/* Wait for the DSP to consume every TX record already posted. */
static int tx_drained(struct roc1_audio_ipc *ipc, unsigned long deadline)
{
	u32 wr = readl(ipc->ring + TX_WR);

	while (readl(ipc->ring + TX_RD) != wr) {
		if (time_after(jiffies, deadline))
			return -ETIMEDOUT;
		usleep_range(200, 400);
	}
	return 0;
}

/* Vendor aud_smsg_irq_handler with dsp_ready true (set at create, so on a
 * first cold boot) hands every record to aud_smsg_ch_send. That drops,
 * without a log, a channel >= AMSG_CH_NR (BOOT_OK has channel 0xbeee)
 * and a channel no driver opened. No UBports e81d25a48 driver opens
 * AMSG_CH_DSP_BTHAL. Other channels have openers and stay errors here.
 */
static bool vendor_discards(struct roc1_audio_ipc *ipc, const struct aud_msg *rec)
{
	u16 ch = le16_to_cpu(rec->channel);

	if (ch == ROC1_AGDSP_BOOT_OK && rec->command == rec->channel &&
	    rec->param[0] == cpu_to_le32(ROC1_AGDSP_BOOT_OK)) {
		ipc->boot_ok++;
		return true;
	}
	if (ch < ROC1_AMSG_CH_NR && ch != ROC1_AMSG_DSP_BTHAL)
		return false;
	if (ipc->discarded++ < 4)
		dev_info(ipc->client.dev,
			 "discarded as vendor ch=%u cmd=%u p=%08x %08x %08x %08x\n",
			 ch, le16_to_cpu(rec->command),
			 le32_to_cpu(rec->param[0]), le32_to_cpu(rec->param[1]),
			 le32_to_cpu(rec->param[2]), le32_to_cpu(rec->param[3]));
	return true;
}

/* Discard what the vendor discards. Pass over the DSP's own log and PCM
 * notices and replies to HW_TRIGGER, as vendor aud_send_cmd drains them
 * before each send. DSP ASSERT and any other record are errors. The ring
 * index never runs more than SLOTS ahead.
 */
static int take_reply(struct roc1_audio_ipc *ipc, u16 channel, u16 command,
		      unsigned long deadline, struct aud_msg *reply)
{
	void __iomem *ring = ipc->ring;
	u32 rd = readl(ring + RX_RD), wr;
	long left;

	for (;;) {
		wr = readl(ring + RX_WR);
		if (wr - rd > SLOTS)
			return -EOVERFLOW;
		while (rd != wr) {
			memcpy_fromio(reply, ring + HALF + (rd % SLOTS) * sizeof(*reply),
				      sizeof(*reply));
			writel(++rd, ring + RX_RD);
			if (vendor_discards(ipc, reply))
				continue;
			if (reply->channel == cpu_to_le16(channel) &&
			    reply->command == cpu_to_le16(command))
				return 0;
			if (reply->channel == cpu_to_le16(ROC1_AMSG_DSP_LOG) ||
			    reply->channel == cpu_to_le16(ROC1_AMSG_DSP_PCM) ||
			    (reply->channel == cpu_to_le16(ROC1_AMSG_VBC_CTL) &&
			     reply->command == cpu_to_le16(ROC1_VBC_FUNC_HW_TRIGGER))) {
				ipc->skipped++;
				continue;
			}
			/* aud_smsg_irq_handler: the DSP reports a fatal fault. */
			if (reply->channel == cpu_to_le16(ROC1_AMSG_DSP_ASSERT_CTL) &&
			    reply->command == cpu_to_le16(ROC1_AGDSP_ASSERT)) {
				dev_err(ipc->client.dev, "DSP ASSERT p=%08x %08x %08x %08x\n",
					le32_to_cpu(reply->param[0]), le32_to_cpu(reply->param[1]),
					le32_to_cpu(reply->param[2]), le32_to_cpu(reply->param[3]));
				return -EPIPE;
			}
			dev_err(ipc->client.dev,
				"unexpected record ch=%u cmd=%u p=%08x %08x %08x %08x\n",
				le16_to_cpu(reply->channel), le16_to_cpu(reply->command),
				le32_to_cpu(reply->param[0]), le32_to_cpu(reply->param[1]),
				le32_to_cpu(reply->param[2]), le32_to_cpu(reply->param[3]));
			return -EPROTO;
		}
		left = (long)deadline - (long)jiffies;
		if (left <= 0)
			return -ETIMEDOUT;
		if (!wait_for_completion_timeout(&ipc->rx, left) &&
		    readl(ring + RX_WR) == rd)
			return -ETIMEDOUT;
	}
}

/* Vendor aud_send_cmd empties the receive queue before a send. Here only
 * records take_reply would also pass over may be pending.
 */
static int drain(struct roc1_audio_ipc *ipc)
{
	struct aud_msg rec;
	int ret = take_reply(ipc, U16_MAX, U16_MAX, jiffies, &rec);

	return ret == -ETIMEDOUT ? 0 : (ret ?: -EPROTO);
}

static int post(struct roc1_audio_ipc *ipc, const struct aud_msg *msg, u32 p0)
{
	void __iomem *ring = ipc->ring;
	u32 tx = readl(ring + TX_WR);

	if (readl(ring + TX_RD) != tx)
		return -EPROTO;
	memcpy_toio(ring + (tx % SLOTS) * sizeof(*msg), msg, sizeof(*msg));
	wmb();
	writel(tx + 1, ring + TX_WR);
	ipc->tx_words[0] = p0;
	ipc->tx_words[1] = ((u32)le16_to_cpu(msg->command) << 16) |
			   le16_to_cpu(msg->channel);
	reinit_completion(&ipc->rx);
	return mbox_send_message(ipc->chan, ipc->tx_words) < 0 ? -EIO : 0;
}

int roc1_audio_cmd(struct roc1_audio_ipc *ipc, u16 channel, u16 command,
		   u32 scene, u32 stream, const void *param, size_t len)
{
	struct aud_msg msg = {
		.command = cpu_to_le16(command), .channel = cpu_to_le16(channel),
		.param = { cpu_to_le32(scene), cpu_to_le32(stream),
			   cpu_to_le32(0x87780000) },
	};
	unsigned long deadline;
	struct aud_msg reply;
	u32 tx;
	int ret;

	if (ipc->failed || !ipc->ring || !ipc->cmd || !ipc->ready || !param ||
	    !len || len > 0x400)
		return -EINVAL;
	/* Neither overwrite a pending command nor accept a stale reply. */
	ipc->failed = true;
	deadline = jiffies + msecs_to_jiffies(ipc->reply_ms ?: 100);
	ret = tx_drained(ipc, deadline) ?: drain(ipc);
	if (ret)
		return ret;
	tx = readl(ipc->ring + TX_WR);
	memcpy_toio(ipc->cmd, param, len);
	ret = post(ipc, &msg, scene);
	if (ret)
		return ret;
	ret = take_reply(ipc, channel, command, deadline, &reply);
	if (ret)
		return ret;
	if (readl(ipc->ring + TX_RD) != tx + 1 || reply.param[3])
		return -EPROTO;
	ipc->failed = false;
	return 0;
}

int roc1_audio_notify(struct roc1_audio_ipc *ipc, u16 channel, u16 command,
		      u32 p0, u32 p1, u32 p2, u32 p3)
{
	struct aud_msg msg = {
		.command = cpu_to_le16(command), .channel = cpu_to_le16(channel),
		.param = { cpu_to_le32(p0), cpu_to_le32(p1), cpu_to_le32(p2),
			   cpu_to_le32(p3) },
	};
	int ret;

	if (ipc->failed || !ipc->ring || !ipc->ready)
		return -EINVAL;
	ipc->failed = true;
	ret = tx_drained(ipc, jiffies + msecs_to_jiffies(ipc->reply_ms ?: 100)) ?: drain(ipc);
	if (!ret)
		ret = post(ipc, &msg, p0);
	if (!ret)
		ipc->failed = false;
	return ret;
}

/* Only after the last command. Synchronizes the mailbox IRQs. */
void roc1_audio_close(struct roc1_audio_ipc *ipc)
{
	if (!IS_ERR_OR_NULL(ipc->chan))
		mbox_free_channel(ipc->chan);
	ipc->chan = NULL;
	ipc->ready = false;
}

/* First AP access in a serialized cold session. Vendor agdsp_access_enable
 * uses a separate access count: caller must own the first reference. A
 * BOOT_OK alone does not prove the access-state grant. Never undo the access
 * bit on timeout: the remote may already have fetched the wake request.
 */
int roc1_audio_first_wake(struct roc1_audio_ipc *ipc, struct regmap *aon,
			  struct regmap *pmu)
{
	u32 value;
	int ret;

	if (!ipc->ready || ipc->failed || IS_ERR_OR_NULL(ipc->chan))
		return -EINVAL;
	ipc->failed = true;
	ret = regmap_update_bits(aon, 0x14c, BIT(5), BIT(5));
	if (ret)
		return ret;
	ret = regmap_read(aon, 0x14c, &value);
	if (ret || !(value & BIT(5)))
		return ret ?: -EIO;
	ipc->tx_words[0] = 100;
	ipc->tx_words[1] = 0;
	ret = mbox_send_message(ipc->chan, ipc->tx_words);
	if (ret < 0)
		return ret;
	udelay(20);
	ret = regmap_read_poll_timeout(pmu, 0x58c, value, !(value & 0xff), 5, 100000);
	if (!ret)
		ipc->failed = false;
	return ret;
}

/* agdsp_access_disable at count zero: clear the manual enable bit. */
int roc1_audio_access_release(struct roc1_audio_ipc *ipc, struct regmap *aon)
{
	u32 value;
	int ret;

	ret = regmap_update_bits(aon, 0x14c, BIT(5), 0);
	if (ret)
		return ret;
	ret = regmap_read(aon, 0x14c, &value);
	return ret ?: (value & BIT(5) ? -EIO : 0);
}
