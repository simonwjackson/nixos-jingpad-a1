// SPDX-License-Identifier: GPL-2.0-only
/* Daily-audio playback PCM: the Stage B zero-samples PCM
 * (roc1-ap01-pcm.c with stage-a-files.patch) for any number of streams per
 * boot, plus one fixed in-kernel tone.
 *
 * Kept from Stage B: two planar MEM_TO_DEV lanes in the private DDR pool,
 * 16 periods of 160 frames, one paired ALSA notification from the lagging
 * lane, XRUN on a lane fault, a skew over two periods or a lag of half the
 * ring, the pointer from the live DMA source address, no mmap, user writes
 * accepted only when every byte is zero and at most MAX_FRAMES per stream,
 * the checked stop (counters held for two period times) and the pinning of
 * both lanes on a failed stop.
 *
 * Changed: a stream may follow a stream. An open needs the previous stream
 * stopped and held, nothing pinned and both rings zero. After the checked
 * stop both rings are zeroed and read back zero, because a tone stream
 * leaves samples in one of them.
 *
 * The tone (Stage C entry gate 3, roc1-daily.h): no sample comes from user
 * space. The owner arms one lane before the stream (roc1_daily_pcm_set_tone);
 * at START the PCM latches it. The rings belong to the driver: after each
 * paired period it writes the period that the DMA reads 15 periods later
 * (50 ms ahead), from the constant table below and the constant envelope,
 * into the armed lane, and zeros into the other lane.
 */
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/uio.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include "roc1-ap01-dma.h"
#include "roc1-daily.h"

#define FRAMES (ROC1_PERIODS * ROC1_LANE_PERIOD / 2)
#define PERIOD_FRAMES (ROC1_LANE_PERIOD / 2)
#define MAX_FRAMES 48000
/* Runaway guard: the bounded stream plus one ring of drain slack. */
#define MAX_PERIODS (MAX_FRAMES / PERIOD_FRAMES + ROC1_PERIODS)
#define SAMPLES (ROC1_PERIODS * ROC1_LANE_PERIOD)	/* bytes per lane */

/* round(328 * sin(2 pi i / 48)), i = 0..47 */
static const s16 tone_cycle[ROC1_TONE_PERIOD_FRAMES] = {
	0, 43, 85, 126, 164, 200, 232, 260, 284, 303, 317, 325,
	328, 325, 317, 303, 284, 260, 232, 200, 164, 126, 85, 43,
	0, -43, -85, -126, -164, -200, -232, -260, -284, -303, -317, -325,
	-328, -325, -317, -303, -284, -260, -232, -200, -164, -126, -85, -43,
};
static_assert(ROC1_TONE_START % PERIOD_FRAMES == 0 && ROC1_TONE_FRAMES % PERIOD_FRAMES == 0);
static_assert(ROC1_TONE_START + ROC1_TONE_FRAMES + FRAMES <= MAX_FRAMES);
static_assert(2 * ROC1_TONE_RAMP <= ROC1_TONE_FRAMES);

/* Frame n of the burst: the table times a linear envelope that rises from
 * 0 over the first ROC1_TONE_RAMP frames and falls to 0 over the last.
 */
static s16 tone_sample(long n)
{
	long env;

	if (n < 0 || n >= ROC1_TONE_FRAMES)
		return 0;
	env = min3(n, (long)ROC1_TONE_FRAMES - 1 - n, (long)ROC1_TONE_RAMP);
	return tone_cycle[n % ROC1_TONE_PERIOD_FRAMES] * env / ROC1_TONE_RAMP;
}

struct daily_pcm;
struct daily_lane {
	struct daily_pcm *pcm;
	struct roc1_lane mem;
	struct dma_chan *chan;
	dma_cookie_t cookie;
	atomic_t periods;
	atomic_t failed;
};
struct daily_pcm {
	struct device *dev;
	struct daily_lane lanes[2];
	struct workqueue_struct *wq;
	struct work_struct work;
	struct snd_pcm_substream *sub;
	unsigned int notified, written, first_count, last_count, end_reads;
	/* Tone: the armed lane (-1 none), the lane of this stream, the last
	 * period index written into the rings and the tone samples written.
	 */
	int armed, tone;
	unsigned int filled, tone_written;
	s16 tone_peak;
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

/* Period k of the stream into its ring slot: the tone lane from the
 * table, the other lane zero. Coherent memory: no cache maintenance.
 */
static void fill_period(struct daily_pcm *p, unsigned int k)
{
	unsigned int i, slot = k % ROC1_PERIODS;
	long frame = (long)k * PERIOD_FRAMES - ROC1_TONE_START;
	s16 *ring;
	int lane;

	for (lane = 0; lane < 2; lane++) {
		ring = (s16 *)p->lanes[lane].mem.cpu + slot * PERIOD_FRAMES;
		for (i = 0; i < PERIOD_FRAMES; i++) {
			s16 v = lane == p->tone ? tone_sample(frame + i) : 0;

			WRITE_ONCE(ring[i], v);
			if (v) {
				p->tone_written++;
				p->tone_peak = max_t(s16, p->tone_peak, abs(v));
			}
		}
	}
}

/* One ALSA notification for both lanes. The work can run late; it catches
 * up from the lagging lane's count. A lane fault, a lane more than two
 * periods ahead, or a lag of half the ring is an XRUN, never a retry.
 * With a tone armed it then writes ahead up to period done + 15.
 */
static void paired_work(struct work_struct *work)
{
	struct daily_pcm *p = container_of(work, struct daily_pcm, work);
	struct snd_pcm_substream *s = p->sub;
	unsigned int left, right, done;

	snd_pcm_stream_lock(s);
	left = atomic_read(&p->lanes[0].periods);
	right = atomic_read(&p->lanes[1].periods);
	done = min(left, right);
	if (p->active && (atomic_read(&p->lanes[0].failed) ||
	    atomic_read(&p->lanes[1].failed) || max(left, right) > done + 2 ||
	    max(left, right) > MAX_PERIODS || done > p->notified + ROC1_PERIODS / 2)) {
		dev_err(p->dev, "zero XRUN lanes %u/%u notified %u faults %d/%d\n",
			left, right, p->notified, atomic_read(&p->lanes[0].failed),
			atomic_read(&p->lanes[1].failed));
		p->xrun_reason = p->xrun_reason ?: "lane fault, skew or lag";
		snd_pcm_stop(s, SNDRV_PCM_STATE_XRUN);
	} else if (p->active && done > p->notified) {
		p->last = ktime_get();
		p->last_count = done;
		if (!p->notified) {
			p->first = p->last;
			p->first_count = done;
		}
		p->notified = done;
		while (p->tone >= 0 && p->filled < done + ROC1_PERIODS - 1)
			fill_period(p, ++p->filled);
		snd_pcm_period_elapsed_under_stream_lock(s);
	}
	snd_pcm_stream_unlock(s);
}

static void lane_period(void *arg, const struct dmaengine_result *result)
{
	struct daily_lane *lane = arg;

	if (READ_ONCE(lane->pcm->active)) {
		if (!result || result->result != DMA_TRANS_NOERROR)
			atomic_set(&lane->failed, 1);
		else
			atomic_inc(&lane->periods);
		queue_work(lane->pcm->wq, &lane->pcm->work);
	}
}

static bool rings_zero(struct daily_pcm *p)
{
	return !memchr_inv(p->lanes[0].mem.cpu, 0, SAMPLES) &&
	       !memchr_inv(p->lanes[1].mem.cpu, 0, SAMPLES);
}

static int pcm_open(struct snd_soc_component *c, struct snd_pcm_substream *s)
{
	struct daily_pcm *p = dev_get_drvdata(c->dev);

	if (p->sub || p->pinned || !s->pcm->nonatomic || s->stream != SNDRV_PCM_STREAM_PLAYBACK)
		return -EBUSY;
	if (p->ran && !(p->stopped_held && p->zeroed))
		return -EIO;
	if (!rings_zero(p))
		return -EIO;
	s->runtime->hw = limits;
	p->notified = p->written = p->first_count = p->last_count = p->end_reads = 0;
	p->filled = ROC1_PERIODS - 1;
	p->tone = -1;
	p->tone_written = 0;
	p->tone_peak = 0;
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
	struct daily_pcm *p = dev_get_drvdata(c->dev);

	cancel_work_sync(&p->work);
	p->sub = NULL;
	p->armed = -1;
	return 0;
}

static int pcm_copy(struct snd_soc_component *c, struct snd_pcm_substream *s,
		    int channel, unsigned long pos, struct iov_iter *it, unsigned long bytes)
{
	struct daily_pcm *p = dev_get_drvdata(c->dev);
	u8 buf[64];
	unsigned long done = 0;

	if (!IS_ALIGNED(pos | bytes, 4) || pos >= FRAMES * 4 || bytes > FRAMES * 4 - pos ||
	    bytes / 4 > MAX_FRAMES - p->written)
		return -EINVAL;
	while (done < bytes) {
		size_t n = min_t(unsigned long, bytes - done, sizeof(buf));

		if (!copy_from_iter_full(buf, n, it))
			return -EFAULT;
		if (memchr_inv(buf, 0, n))
			return -EPERM;
		done += n;
	}
	/* The rings belong to the driver: only the count moves. */
	p->written += bytes / 4;
	return 0;
}

/* Requests are already gated by the VBC DAI (it stops first). After both
 * lanes are synchronized, the counters must hold for two period times;
 * then both rings are zeroed and read back zero.
 */
static int pcm_stop(struct daily_pcm *p)
{
	unsigned int left, right, i;
	s64 span;
	int ret;

	WRITE_ONCE(p->active, false);
	ret = roc1_lanes_stop(p->lanes[0].chan, p->lanes[1].chan);
	if (ret) {
		p->pinned = true;
		dev_err(p->dev, "zero stop failed %d; lanes and rings pinned\n", ret);
		return ret;
	}
	left = atomic_read(&p->lanes[0].periods);
	right = atomic_read(&p->lanes[1].periods);
	msleep(DIV_ROUND_UP(2 * PERIOD_FRAMES * 1000, 48000) + 1);
	p->stopped_held = left == atomic_read(&p->lanes[0].periods) &&
			  right == atomic_read(&p->lanes[1].periods);
	if (p->stopped_held)
		for (i = 0; i < 2; i++)
			memset(p->lanes[i].mem.cpu, 0, SAMPLES);
	p->zeroed = p->stopped_held && rings_zero(p);
	span = ktime_us_delta(p->last, p->first);
	dev_info(p->dev, "zero stop lanes %u/%u notified %u written %u faults %d/%d span_us %lld mean_us %lld stopped %s rings %s\n",
		 left, right, p->notified, p->written,
		 atomic_read(&p->lanes[0].failed), atomic_read(&p->lanes[1].failed),
		 span, p->last_count > p->first_count ?
		 div_s64(span, p->last_count - p->first_count) : -1,
		 p->stopped_held ? "held" : "MOVED", p->zeroed ? "zeroed" : "NOT-ZEROED");
	if (p->tone >= 0)
		dev_info(p->dev, "tone lane %d nonzero samples %u peak %d periods %u..%u filled to %u\n",
			 p->tone, p->tone_written, p->tone_peak,
			 ROC1_TONE_START / PERIOD_FRAMES,
			 (ROC1_TONE_START + ROC1_TONE_FRAMES) / PERIOD_FRAMES - 1, p->filled);
	return p->zeroed ? 0 : -EIO;
}

static int pcm_trigger(struct snd_soc_component *c, struct snd_pcm_substream *s, int cmd)
{
	struct daily_pcm *p = dev_get_drvdata(c->dev);
	struct snd_pcm_runtime *rt = s->runtime;
	struct dma_async_tx_descriptor *desc;
	int i, ret;

	if (p->pinned)
		return -EIO;
	if (cmd == SNDRV_PCM_TRIGGER_STOP || cmd == SNDRV_PCM_TRIGGER_SUSPEND) {
		/* The core sets the new state after this callback. A stop with no
		 * driver reason is a core XRUN (stop_threshold), a drain or a close.
		 */
		if (!p->active)
			return 0;
		dev_info_ratelimited(p->dev, "zero trigger %d state %d hw_ptr %lu appl_ptr %lu avail %lu reason %s end_reads %u\n",
				     cmd, (__force int)rt->state, rt->status->hw_ptr, rt->control->appl_ptr,
				     snd_pcm_playback_avail(rt), p->xrun_reason ?: "none",
				     p->end_reads);
		return pcm_stop(p);
	}
	if (cmd != SNDRV_PCM_TRIGGER_START || p->started)
		return -EINVAL;
	p->started = p->ran = true;
	p->tone = p->armed;
	if (p->tone >= 0)
		dev_info(p->dev, "tone armed on lane %d: %d frames at peak %d from frame %d\n",
			 p->tone, ROC1_TONE_FRAMES, ROC1_TONE_PEAK, ROC1_TONE_START);
	for (i = 0; i < 2; i++) {
		struct daily_lane *l = &p->lanes[i];

		desc = roc1_lane_prepare(l->chan, &l->mem, i);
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

static snd_pcm_uframes_t pointer_xrun(struct daily_pcm *p, const char *reason)
{
	p->xrun_reason = p->xrun_reason ?: reason;
	return SNDRV_PCM_POS_XRUN;
}

static snd_pcm_uframes_t pcm_pointer(struct snd_soc_component *c, struct snd_pcm_substream *s)
{
	struct daily_pcm *p = dev_get_drvdata(c->dev);
	unsigned int i, pos[2];

	if (!p->active)
		return 0;
	for (i = 0; i < 2; i++) {
		struct daily_lane *l = &p->lanes[i];
		struct dma_tx_state state = {};
		enum dma_status status;
		dma_addr_t end = l->mem.bus + FRAMES * 2;

		/* The live source bus address; one past the ring before the link
		 * reloads node 0 is position 0 (Stage B).
		 */
		status = dmaengine_tx_status(l->chan, l->cookie, &state);
		if (status == DMA_IN_PROGRESS && state.residue == end) {
			p->end_reads++;
			state.residue = l->mem.bus;
		}
		if (status != DMA_IN_PROGRESS || state.residue < l->mem.bus ||
		    state.residue >= end || !IS_ALIGNED(state.residue, 2)) {
			dev_err_ratelimited(p->dev, "zero pointer XRUN lane %u status %d src offset %lld\n",
					    i, status, (long long)state.residue - (long long)l->mem.bus);
			return pointer_xrun(p, "pointer out of ring");
		}
		pos[i] = (state.residue - l->mem.bus) / 2;
	}
	if ((pos[0] + FRAMES - pos[1]) % FRAMES <= 80)
		return pos[1];
	if ((pos[1] + FRAMES - pos[0]) % FRAMES <= 80)
		return pos[0];
	dev_err_ratelimited(p->dev, "zero pointer XRUN skew %u/%u\n", pos[0], pos[1]);
	return pointer_xrun(p, "pointer lane skew");
}

static const struct snd_soc_component_driver component = {
	.name = "roc1-daily-pcm", .open = pcm_open, .close = pcm_close,
	.copy = pcm_copy, .trigger = pcm_trigger, .pointer = pcm_pointer,
};

/* The owner keeps both channels, their allocations and this device for
 * the boot. Unbind is not exposed.
 */
int roc1_daily_pcm_register(struct device *dev, struct dma_chan *left, struct dma_chan *right)
{
	struct daily_pcm *p;
	int i, ret;

	if (!left || !right || left == right)
		return -EINVAL;
	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->wq = alloc_ordered_workqueue("roc1-daily-pcm", WQ_HIGHPRI);
	if (!p->wq)
		return -ENOMEM;
	p->dev = dev;
	p->armed = p->tone = -1;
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

int roc1_daily_pcm_set_tone(struct device *dev, int lane)
{
	struct daily_pcm *p = dev_get_drvdata(dev);

	if (!p || lane < -1 || lane > 1)
		return -EINVAL;
	if (p->sub)
		return -EBUSY;
	p->armed = lane;
	return 0;
}

bool roc1_daily_pcm_idle(struct device *dev)
{
	struct daily_pcm *p = dev_get_drvdata(dev);

	return p && !p->sub && !p->active && !p->pinned &&
	       (!p->ran || (p->stopped_held && p->zeroed)) && rings_zero(p);
}
