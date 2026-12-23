// SPDX-License-Identifier: GPL-2.0-only
/* Daily-audio capture PCM: the stage mic PCM (roc1-mic-pcm.c) for any
 * number of captures per boot. Two planar DEV_TO_MEM lanes (AD0 left, AD1
 * right) into the private DDR pool, interleaved only in the copy to the
 * reader. No mmap, no user-selected DMA geometry, at most ROC1_MIC_FRAMES
 * frames per open. The rings are zeroed and read back zero after the
 * checked stop; an open needs the previous capture stopped, held and
 * zeroed, and nothing pinned.
 *
 * Lane shape from UBports sprd-fe-dai.c (NORMAL_AP01 capture: 2-byte width,
 * VBC_AUDRCD01_FRAGMENT 80 samples = 160 bytes per request, requests 3/4,
 * FIFO RD_0/RD_1 at VBC +0x08/+0x0c) and sprd-dmaengine-pcm.c (DEV_TO_MEM,
 * fixed source, destination step = width, fragment request, one interrupt
 * per period). The vendor puts normal capture in AON IRAM
 * (is_normal_cap_use_iram); this port uses the same DDR pool as Stage B.
 */
#include <linux/delay.h>
#include <linux/dma/sprd-dma.h>
#include <linux/ktime.h>
#include <linux/uio.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include "roc1-ap01-dma.h"
#include "roc1-mic.h"
#include "roc1-daily.h"

#define SAMPLES		(ROC1_PERIODS * ROC1_LANE_PERIOD)	/* bytes per lane */
#define DESC_BYTES	64	/* sizeof(struct sprd_dma_chn_hw), as roc1-ap01-dma.c */
#define FRAMES		(SAMPLES / 2)
#define PERIOD_FRAMES	(ROC1_LANE_PERIOD / 2)
#define MAX_PERIODS	(ROC1_MIC_FRAMES / PERIOD_FRAMES + ROC1_PERIODS)
#define FIFO_RD0	0x01480008	/* VBC_AUDRCD_FIFO_RD_0, DSP-side alias */

struct mic_pcm;
struct mic_lane {
	struct mic_pcm *pcm;
	struct roc1_lane mem;
	struct dma_chan *chan;
	dma_cookie_t cookie;
	atomic_t periods;
	atomic_t failed;
};
struct mic_pcm {
	struct device *dev;
	struct mic_lane lanes[2];
	struct workqueue_struct *wq;
	struct work_struct work;
	struct snd_pcm_substream *sub;
	unsigned int notified, read, first_count, last_count, end_reads;
	const char *xrun_reason;
	ktime_t first, last;
	bool active, started, ran, pinned, stopped_held, zeroed;
};

static const struct snd_pcm_hardware limits = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BATCH,
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.rates = SNDRV_PCM_RATE_48000, .rate_min = 48000, .rate_max = 48000,
	.channels_min = 2, .channels_max = 2,
	.buffer_bytes_max = FRAMES * 4,
	.period_bytes_min = ROC1_LANE_PERIOD * 2,
	.period_bytes_max = ROC1_LANE_PERIOD * 2,
	.periods_min = ROC1_PERIODS, .periods_max = ROC1_PERIODS,
};

/* One ALSA notification for both lanes, from the lagging lane's count. A
 * lane fault, a skew of more than two periods, a lag of half the ring or
 * more periods than the bounded capture is an XRUN, never a retry.
 */
static void paired_work(struct work_struct *work)
{
	struct mic_pcm *p = container_of(work, struct mic_pcm, work);
	struct snd_pcm_substream *s = p->sub;
	unsigned int left, right, done;

	snd_pcm_stream_lock(s);
	left = atomic_read(&p->lanes[0].periods);
	right = atomic_read(&p->lanes[1].periods);
	done = min(left, right);
	if (p->active && (atomic_read(&p->lanes[0].failed) ||
	    atomic_read(&p->lanes[1].failed) || max(left, right) > done + 2 ||
	    max(left, right) > MAX_PERIODS || done > p->notified + ROC1_PERIODS / 2)) {
		dev_err(p->dev, "mic XRUN lanes %u/%u notified %u faults %d/%d\n",
			left, right, p->notified, atomic_read(&p->lanes[0].failed),
			atomic_read(&p->lanes[1].failed));
		p->xrun_reason = p->xrun_reason ?: "lane fault, skew, lag or bound";
		snd_pcm_stop(s, SNDRV_PCM_STATE_XRUN);
	} else if (p->active && done > p->notified) {
		p->last = ktime_get();
		p->last_count = done;
		if (!p->notified) {
			p->first = p->last;
			p->first_count = done;
		}
		p->notified = done;
		snd_pcm_period_elapsed_under_stream_lock(s);
	}
	snd_pcm_stream_unlock(s);
}

static void lane_period(void *arg, const struct dmaengine_result *result)
{
	struct mic_lane *lane = arg;

	if (READ_ONCE(lane->pcm->active)) {
		if (!result || result->result != DMA_TRANS_NOERROR)
			atomic_set(&lane->failed, 1);
		else
			atomic_inc(&lane->periods);
		queue_work(lane->pcm->wq, &lane->pcm->work);
	}
}

static struct dma_async_tx_descriptor *lane_prepare(struct mic_lane *l, unsigned int index)
{
	struct sprd_dma_linklist link = {};
	struct dma_slave_config cfg = {};
	struct scatterlist sg[ROC1_PERIODS];
	struct dma_async_tx_descriptor *desc;
	unsigned long flags;
	int i, ret;

	if (!l->mem.cpu || index > 1)
		return ERR_PTR(-EINVAL);
	cfg.direction = DMA_DEV_TO_MEM;
	cfg.src_addr = FIFO_RD0 + 4 * index;
	cfg.src_addr_width = DMA_SLAVE_BUSWIDTH_2_BYTES;
	cfg.dst_addr_width = DMA_SLAVE_BUSWIDTH_2_BYTES;
	cfg.src_maxburst = 160;	/* sprd-dma writes it as the fragment byte count */
	ret = dmaengine_slave_config(l->chan, &cfg);
	if (ret)
		return ERR_PTR(ret);
	sg_init_table(sg, ARRAY_SIZE(sg));
	for (i = 0; i < ARRAY_SIZE(sg); i++) {
		sg_dma_address(&sg[i]) = l->mem.bus + i * ROC1_LANE_PERIOD;
		sg_dma_len(&sg[i]) = ROC1_LANE_PERIOD;
	}
	link.virt_addr = (unsigned long)l->mem.cpu + SAMPLES;
	link.phy_addr = l->mem.bus + SAMPLES;
	flags = SPRD_DMA_FLAGS(SPRD_DMA_CHN_MODE_NONE, SPRD_DMA_NO_TRG,
			       SPRD_DMA_FRAG_REQ, SPRD_DMA_TRANS_INT);
	desc = l->chan->device->device_prep_slave_sg(l->chan, sg, ARRAY_SIZE(sg),
						     DMA_DEV_TO_MEM, flags, &link);
	return desc ?: ERR_PTR(-ENOMEM);
}

static int pcm_open(struct snd_soc_component *c, struct snd_pcm_substream *s)
{
	struct mic_pcm *p = dev_get_drvdata(c->dev);

	if (p->sub || p->pinned || !s->pcm->nonatomic || s->stream != SNDRV_PCM_STREAM_CAPTURE)
		return -EBUSY;
	if (p->ran && !(p->stopped_held && p->zeroed))
		return -EIO;
	s->runtime->hw = limits;
	p->notified = p->read = p->first_count = p->last_count = p->end_reads = 0;
	p->xrun_reason = NULL;
	p->started = p->stopped_held = p->zeroed = false;
	atomic_set(&p->lanes[0].periods, 0);
	atomic_set(&p->lanes[1].periods, 0);
	atomic_set(&p->lanes[0].failed, 0);
	atomic_set(&p->lanes[1].failed, 0);
	p->sub = s;
	return 0;
}

static int pcm_close(struct snd_soc_component *c, struct snd_pcm_substream *s)
{
	struct mic_pcm *p = dev_get_drvdata(c->dev);

	cancel_work_sync(&p->work);
	p->sub = NULL;
	return 0;
}

/* Interleave the two planar rings into the reader's buffer. pos and bytes
 * are in the 4-byte frame space of the ALSA buffer.
 */
static int pcm_copy(struct snd_soc_component *c, struct snd_pcm_substream *s,
		    int channel, unsigned long pos, struct iov_iter *it, unsigned long bytes)
{
	struct mic_pcm *p = dev_get_drvdata(c->dev);
	const u16 *left = p->lanes[0].mem.cpu, *right = p->lanes[1].mem.cpu;
	unsigned long frame = pos / 4, n = bytes / 4, i, k;
	u16 buf[32];

	if (!IS_ALIGNED(pos | bytes, 4) || pos >= FRAMES * 4 || bytes > FRAMES * 4 - pos ||
	    n > ROC1_MIC_FRAMES - p->read)
		return -EINVAL;
	for (i = 0; i < n; i += k / 2) {
		for (k = 0; k < ARRAY_SIZE(buf) && i + k / 2 < n; k += 2) {
			buf[k] = READ_ONCE(left[frame + i + k / 2]);
			buf[k + 1] = READ_ONCE(right[frame + i + k / 2]);
		}
		if (copy_to_iter(buf, k * 2, it) != k * 2) {
			memzero_explicit(buf, sizeof(buf));
			return -EFAULT;
		}
	}
	memzero_explicit(buf, sizeof(buf));
	p->read += n;
	return 0;
}

/* Requests are already gated by the VBC DAI (it stops first). After both
 * lanes are synchronized the counters must hold for two period times; then
 * both rings are zeroed and read back zero.
 */
static int pcm_stop(struct mic_pcm *p)
{
	unsigned int left, right, i;
	s64 span;
	int ret;

	WRITE_ONCE(p->active, false);
	ret = roc1_lanes_stop(p->lanes[0].chan, p->lanes[1].chan);
	if (ret) {
		p->pinned = true;
		dev_err(p->dev, "mic stop failed %d; lanes and rings pinned, not zeroed\n", ret);
		return ret;
	}
	left = atomic_read(&p->lanes[0].periods);
	right = atomic_read(&p->lanes[1].periods);
	msleep(DIV_ROUND_UP(2 * PERIOD_FRAMES * 1000, 48000) + 1);
	p->stopped_held = left == atomic_read(&p->lanes[0].periods) &&
			  right == atomic_read(&p->lanes[1].periods);
	p->zeroed = p->stopped_held;
	for (i = 0; p->stopped_held && i < 2; i++) {
		memset(p->lanes[i].mem.cpu, 0, SAMPLES);
		p->zeroed = p->zeroed && !memchr_inv(p->lanes[i].mem.cpu, 0, SAMPLES);
	}
	span = ktime_us_delta(p->last, p->first);
	dev_info(p->dev, "mic stop lanes %u/%u notified %u read %u faults %d/%d span_us %lld mean_us %lld stopped %s rings %s\n",
		 left, right, p->notified, p->read,
		 atomic_read(&p->lanes[0].failed), atomic_read(&p->lanes[1].failed),
		 span, p->last_count > p->first_count ?
		 div_s64(span, p->last_count - p->first_count) : -1,
		 p->stopped_held ? "held" : "MOVED", p->zeroed ? "zeroed" : "NOT-ZEROED");
	return p->stopped_held && p->zeroed ? 0 : -EIO;
}

static int pcm_trigger(struct snd_soc_component *c, struct snd_pcm_substream *s, int cmd)
{
	struct mic_pcm *p = dev_get_drvdata(c->dev);
	struct snd_pcm_runtime *rt = s->runtime;
	struct dma_async_tx_descriptor *desc;
	int i, ret;

	if (p->pinned)
		return -EIO;
	if (cmd == SNDRV_PCM_TRIGGER_STOP || cmd == SNDRV_PCM_TRIGGER_SUSPEND) {
		if (!p->active)
			return 0;
		dev_info_ratelimited(p->dev, "mic trigger %d state %d hw_ptr %lu appl_ptr %lu avail %lu reason %s end_reads %u\n",
				     cmd, (__force int)rt->state, rt->status->hw_ptr,
				     rt->control->appl_ptr, snd_pcm_capture_avail(rt),
				     p->xrun_reason ?: "none", p->end_reads);
		return pcm_stop(p);
	}
	if (cmd != SNDRV_PCM_TRIGGER_START || p->started)
		return -EINVAL;
	p->started = p->ran = true;
	for (i = 0; i < 2; i++) {
		struct mic_lane *l = &p->lanes[i];

		desc = lane_prepare(l, i);
		if (IS_ERR(desc)) {
			ret = PTR_ERR(desc);
			goto stop;
		}
		desc->callback_result = lane_period;
		desc->callback_param = l;
		l->cookie = dmaengine_submit(desc);
		ret = dma_submit_error(l->cookie);
		if (ret)
			goto stop;
	}
	WRITE_ONCE(p->active, true);
	for (i = 0; i < 2; i++)
		dma_async_issue_pending(p->lanes[i].chan);
	return 0;
stop:
	return pcm_stop(p) ?: ret;
}

static snd_pcm_uframes_t pointer_xrun(struct mic_pcm *p, const char *reason)
{
	p->xrun_reason = p->xrun_reason ?: reason;
	return SNDRV_PCM_POS_XRUN;
}

static snd_pcm_uframes_t pcm_pointer(struct snd_soc_component *c, struct snd_pcm_substream *s)
{
	struct mic_pcm *p = dev_get_drvdata(c->dev);
	unsigned int i, pos[2];

	if (!p->active)
		return 0;
	for (i = 0; i < 2; i++) {
		struct mic_lane *l = &p->lanes[i];
		struct dma_tx_state state = {};
		enum dma_status status;
		dma_addr_t end = l->mem.bus + SAMPLES;

		/* For DEV_TO_MEM this provider returns the live destination bus
		 * address. One past the ring, before the link reloads node 0,
		 * is position 0 (as for the Stage B source address).
		 */
		status = dmaengine_tx_status(l->chan, l->cookie, &state);
		if (status == DMA_IN_PROGRESS && state.residue == end) {
			p->end_reads++;
			state.residue = l->mem.bus;
		}
		if (status != DMA_IN_PROGRESS || state.residue < l->mem.bus ||
		    state.residue >= end || !IS_ALIGNED(state.residue, 2)) {
			dev_err_ratelimited(p->dev, "mic pointer XRUN lane %u status %d dst offset %lld\n",
					    i, status, (long long)state.residue - (long long)l->mem.bus);
			return pointer_xrun(p, "pointer out of ring");
		}
		pos[i] = (state.residue - l->mem.bus) / 2;
	}
	/* The lagging lane is the position: both lanes hold valid samples up
	 * to it. A skew over one hardware request (80 frames) is an XRUN.
	 */
	if ((pos[0] + FRAMES - pos[1]) % FRAMES <= 80)
		return pos[1];
	if ((pos[1] + FRAMES - pos[0]) % FRAMES <= 80)
		return pos[0];
	dev_err_ratelimited(p->dev, "mic pointer XRUN skew %u/%u\n", pos[0], pos[1]);
	return pointer_xrun(p, "pointer lane skew");
}

static const struct snd_soc_component_driver component = {
	.name = "roc1-daily-mic-pcm", .open = pcm_open, .close = pcm_close,
	.copy = pcm_copy, .trigger = pcm_trigger, .pointer = pcm_pointer,
};

/* The owner keeps both channels, their allocations and this device for
 * the boot. Unbind is not exposed.
 */
int roc1_daily_mic_pcm_register(struct device *dev, struct dma_chan *left, struct dma_chan *right)
{
	struct mic_pcm *p;
	int i, ret;

	if (!left || !right || left == right)
		return -EINVAL;
	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->wq = alloc_ordered_workqueue("roc1-daily-mic", WQ_HIGHPRI);
	if (!p->wq)
		return -ENOMEM;
	p->dev = dev;
	p->lanes[0].chan = left;
	p->lanes[1].chan = right;
	INIT_WORK(&p->work, paired_work);
	for (i = 0; i < 2; i++) {
		p->lanes[i].pcm = p;
		ret = roc1_lane_alloc(p->lanes[i].chan, &p->lanes[i].mem);
		if (ret)
			goto free;
	}
	dev_set_drvdata(dev, p);
	ret = devm_snd_soc_register_component(dev, &component, NULL, 0);
	if (!ret)
		return 0;
free:
	while (i--)
		roc1_lane_free(p->lanes[i].chan, &p->lanes[i].mem);
	destroy_workqueue(p->wq);
	return ret;
}

bool roc1_daily_mic_pcm_idle(struct device *dev)
{
	struct mic_pcm *p = dev_get_drvdata(dev);

	return p && !p->sub && !p->active && !p->pinned &&
	       (!p->ran || (p->stopped_held && p->zeroed));
}
