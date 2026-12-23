/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ROC1_DAILY_H
#define ROC1_DAILY_H
/* The audio card (README.md in this directory): the Stage B
 * playback link and the stage mic capture link on one card, the DSP cold
 * start at probe, and the two AW87519 speaker PAs. One stream at a time.
 */
#include <linux/types.h>

struct device;
struct dma_chan;

/* Playback PCM (roc1-daily-pcm.c): zero samples from user space only; the
 * one sound it can make is the fixed in-kernel tone below.
 */
int roc1_daily_pcm_register(struct device *dev, struct dma_chan *left, struct dma_chan *right);
/* Lane 0 (left) or 1 (right) for the next stream, -1 for none. Only while
 * no stream is open; the PCM latches it at START and clears it at close.
 */
int roc1_daily_pcm_set_tone(struct device *dev, int lane);
/* Closed, stopped, nothing pinned, both rings zeroed and read back zero. */
bool roc1_daily_pcm_idle(struct device *dev);

/* Capture PCM (roc1-daily-mic-pcm.c): at most ROC1_MIC_FRAMES per open. */
int roc1_daily_mic_pcm_register(struct device *dev, struct dma_chan *left, struct dma_chan *right);
bool roc1_daily_mic_pcm_idle(struct device *dev);

/* The fixed tone (Stage C entry gate 3): 1 kHz at amplitude 328 (-40 dBFS),
 * 200 ms with 10 ms linear ramps from and to zero, starting 100 ms after
 * START, on one lane; the other lane stays zero. Compile-time constants.
 */
#define ROC1_TONE_PERIOD_FRAMES	48	/* 1 kHz at 48 kHz */
#define ROC1_TONE_PEAK		328
#define ROC1_TONE_FRAMES	9600	/* 200 ms */
#define ROC1_TONE_RAMP		480	/* 10 ms */
#define ROC1_TONE_START		4800	/* 100 ms after START */

/* The SC2730 playback component (stage-b/roc1-sc2730-codec.c with
 * daily-files.patch): false requests the DAC soft mute as Stage B does;
 * true writes the vendor digital open value (DAC_MUTE_EN clear) for a tone
 * stream. Only while no stream is open.
 */
void roc1_sc2730_set_unmute(struct device *dev, bool unmute);

/* AW87519 speaker PA (jingpad-aw87519.c, built in). Reset (physical low) unless
 * enabled; enable releases reset, reads the chip ID and writes the vendor
 * rcv scene; disable writes the vendor off scene and asserts reset.
 */
int jingpad_aw87519_enable(struct device *dev);
int jingpad_aw87519_disable(struct device *dev);
/* The reset line reads physically low and the driver holds it asserted. */
bool jingpad_aw87519_in_reset(struct device *dev);

#define ROC1_DAILY_CARD		"JingPadDaily"
#endif
