// SPDX-License-Identifier: GPL-2.0-only
/* The audio session (README.md in this directory): the
 * Stage A cold start at probe, then one card for the boot with the Stage B
 * playback link (VBC AP01 DA, SC2730 DAC and HP drivers, "Ext Spk") and
 * the stage mic capture link (SC2730 ADCs, IIS1, VBC AP01 AD).
 *
 * What is the same as Stage B and stage mic (roc1-silence.c, roc1-mic.c):
 * the clean-codec entry check, the efuse cell, the cold start with the
 * core 5 receiver bound while the DSP is held in reset, the BOOT_OK
 * doorbell, the first AP access, AG_IIS0_EXT_SEL and AG_IIS1_EXT_SEL, the
 * CP short check, then the AGCP children (gate, DMA, VBC, PCM, codec),
 * the STARTUP/HW_TRIGGER/SHUTDOWN payloads, the START route checks of both
 * codec components and the VBC checks at close.
 *
 * What is new:
 * - A normal driver: the module's probe runs the session start once per
 *   boot (firmware roc1-agdsp.bin through firmware_class.path). A failure
 *   after the cold start keeps everything as it is (no card, nothing
 *   released, nothing retried): the next reset clears it.
 * - One stream at a time: an open while the other direction holds the DSP
 *   scene is refused (-EBUSY). Each stream's teardown (PCM stopped, held
 *   and zeroed, codec idle with Stage C gate 4 at STOP, VBC idle, SHUTDOWN
 *   acked, both PAs in reset) is verified before the next STARTUP, or on a
 *   read of the "verify" attribute. A failed check, a missing reply or any
 *   IPC error refuses every later open for the boot. The AP access
 *   reference stays held for the boot.
 * - The speaker PAs: both in reset unless the "Speaker PA" control
 *   selects one for the next playback stream; the "Ext Spk" DAPM event
 *   then enables it after the HP path is up and disables it before the
 *   path goes down, as the vendor hook_spk_aw87xx does. The close puts
 *   both in reset again and sets both controls back to Off.
 * - The tone: "Speaker Tone" arms the fixed in-kernel burst
 *   (roc1-daily-pcm.c) on the same side for the next stream. START is
 *   refused unless the tone side equals the PA side and that PA is the
 *   only one enabled.
 */
#include <linux/delay.h>
#include <linux/dmaengine.h>
#include <linux/firmware.h>
#include <linux/i2c.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/nvmem-consumer.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/spi/spi.h>
#include <sound/soc.h>
#include "roc1-agdsp.h"
#include "roc1-ap01.h"
#include "roc1-audio-ipc.h"
#include "roc1-mic.h"
#include "roc1-silence.h"
#include "roc1-vbc-startup.h"
#include "roc1-daily.h"

#define AGCP_EXT_ACC_AG_SEL	0x3c
#define AG_IIS0_EXT_SEL		BIT(0)
#define AG_IIS1_EXT_SEL		BIT(1)
#define VBC_AUD_EN		0x2c
#define VBC_AUD_CLR		0x30
#define VBC_DMA_EN		0x50
#define VBC_PLY_FIFO_EN		GENMASK(9, 8)
#define VBC_DA01_EN		GENMASK(1, 0)
#define VBC_RCD_FIFO_EN		GENMASK(13, 12)
#define VBC_RCD_SRC_EN		GENMASK(3, 2)
#define VBC_RCD_CLEAR		BIT(3)
#define VBC_AD01_EN		GENMASK(3, 2)

enum { PLAY, CAP, NONE = -1 };
enum { C_DMA, C_VBC, C_VBC_C, C_PCM, C_PCM_C, C_CODEC, C_CODEC_C, C_NR };
static const char *const child_compat[C_NR] = {
	"sprd,sc9860-dma", "jingpad,roc1-daily-vbc", "jingpad,roc1-daily-vbc-capture",
	"jingpad,roc1-daily-pcm", "jingpad,roc1-daily-pcm-capture",
	"jingpad,roc1-daily-codec", "jingpad,roc1-daily-codec-capture",
};
static const char *const dir_name[] = { "playback", "capture" };
static const char *const side_text[] = { "Off", "Left", "Right" };

struct daily {
	struct device *dev;
	struct regmap *pmu, *aon, *agcp, *adi;
	struct device *pmic;
	struct device *pa[2];
	struct roc1_audio_ipc ipc;
	struct roc1_ap01 ap;
	struct roc1_mic_vbc vbc;
	struct roc1_vbc_startup msg;
	u32 neg_cp;
	struct device *child[C_NR];
	struct snd_soc_card card;
	struct snd_soc_dai_link links[2];
	struct snd_soc_dai_link_component dlc[2][3];	/* cpu, codec, platform */
	struct mutex lock;
	/* The direction that holds the DSP scene now; the one closed and not
	 * yet verified. Both NONE when idle and verified.
	 */
	int active, pending;
	bool triggered, shutdown_acked, vbc_idle;
	bool powered, registered, failed;
	unsigned int opens[2], verified[2];
	unsigned int pa_sel, tone_sel;	/* index into side_text */
};

/* drvdata is &d->card from probe on (snd_soc_register_card sets the same
 * pointer on card->dev), as in Stage B.
 */
static struct daily *dev_daily(struct device *dev)
{
	struct snd_soc_card *card = dev_get_drvdata(dev);

	return card ? container_of(card, struct daily, card) : NULL;
}

/* vbc-dai.c fill_dsp_startup_data for NORMAL_AP01: the Stage B payload
 * (roc1-silence.c); capture adds the HAL <only_codec_c> RX2 width 24 bit
 * (roc1-mic.c). The shutdown payload is fill_dsp_shutdown_data.
 */
static void fill_startup(struct roc1_vbc_startup *m, int dir, bool shutdown)
{
	static const struct vbc_id_val mux_tx[] = { {0, 0}, {1, 0}, {2, 2} };
	static const struct vbc_id_val mux_rx[] = { {0, 1}, {1, 1}, {2, 1}, {3, 3} };
	static const struct vbc_id_val iis_do[] = { {0, 0}, {1, 1}, {2, 2}, {3, 2}, {4, 0} };
	static const struct vbc_id_val tx_wd[] = { {0, 1}, {1, 1}, {2, 0} };
	static const struct vbc_id_val rx_wd_p[] = { {0, 1}, {1, 1}, {2, 0}, {3, 0} };
	static const struct vbc_id_val rx_wd_c[] = { {0, 1}, {1, 1}, {2, 1}, {3, 0} };
	int i;

	memset(m, 0, sizeof(*m));
	m->scene = 0;			/* VBC_DAI_ID_NORMAL_AP01 */
	m->stream = dir;		/* SNDRV_PCM_STREAM_PLAYBACK / _CAPTURE */
	m->dac_id = 0;			/* VBC_DA0 */
	m->adc_id = 0;			/* VBC_AD0 */
	if (shutdown)
		return;
	memcpy(m->mux_tx, mux_tx, sizeof(mux_tx));
	memcpy(m->mux_rx, mux_rx, sizeof(mux_rx));
	memcpy(m->iis_do, iis_do, sizeof(iis_do));
	memcpy(m->tx_wd, tx_wd, sizeof(tx_wd));
	memcpy(m->rx_wd, dir == CAP ? rx_wd_c : rx_wd_p, sizeof(rx_wd_p));
	for (i = 0; i < 3; i++)
		m->tx_lr_mod[i].id = i;		/* LEFT_HIGH */
	for (i = 0; i < 4; i++) {
		m->rx_lr_mod[i].id = i;
		m->mst_sel[i].id = i;		/* VBC_MASTER_EXTERNAL */
	}
	m->iis_master_reload = 1;
	m->mixer[0] = (struct vbc_mixer){ 0, 0, 1 };	/* MIXER0_DAC0 INTERCHANGE */
	m->mixer[2] = (struct vbc_mixer){ 0, 2, 1 };	/* MIXER0_DAC1 INTERCHANGE */
	m->ivs_adc_id = 1;
	m->voice_record_type = 1;
}

static bool pas_in_reset(struct daily *d)
{
	return jingpad_aw87519_in_reset(d->pa[0]) && jingpad_aw87519_in_reset(d->pa[1]);
}

static void pas_off(struct daily *d)
{
	jingpad_aw87519_disable(d->pa[0]);
	jingpad_aw87519_disable(d->pa[1]);
}

/* Fail closed for the rest of the boot: no further open, both PAs reset. */
static void session_failed(struct daily *d, const char *why, int ret)
{
	if (!d->failed)
		dev_err(d->dev, "daily audio FAILED: %s %d; every open refused until reset\n", why, ret);
	d->failed = true;
	pas_off(d);
}

/* The teardown of the stream that closed last. Called with d->lock held. */
static int verify_locked(struct daily *d)
{
	int dir = d->pending, ret = 0;
	bool pcm;

	if (dir == NONE)
		return 0;
	d->pending = NONE;
	pcm = dir == PLAY ? roc1_daily_pcm_idle(d->child[C_PCM]) :
			    roc1_daily_mic_pcm_idle(d->child[C_PCM_C]);
	if (!d->shutdown_acked || !d->vbc_idle || !pcm)
		ret = -EIO;
	if (!ret && d->triggered)
		ret = dir == PLAY ? roc1_sc2730_idle_check(d->child[C_CODEC]) :
				    roc1_sc2730_adc_idle_check(d->child[C_CODEC_C]);
	if (!ret && !pas_in_reset(d))
		ret = -EIO;
	if (ret) {
		dev_err(d->dev, "%s teardown FAILED %d: shutdown %d vbc idle %d pcm idle %d PAs reset %d\n",
			dir_name[dir], ret, d->shutdown_acked, d->vbc_idle, pcm, pas_in_reset(d));
		session_failed(d, "teardown", ret);
		return ret;
	}
	d->verified[dir]++;
	dev_info(d->dev, "%s teardown verified (%u of %u)%s; PAs in reset\n", dir_name[dir],
		 d->verified[dir], d->opens[dir], d->triggered ? "" : "; no START, codec not checked");
	return 0;
}

static int scene_open(struct daily *d, int dir)
{
	int ret;

	mutex_lock(&d->lock);
	if (d->failed || !d->registered) {
		ret = -EIO;
		goto out;
	}
	if (d->active != NONE) {
		ret = -EBUSY;
		goto out;
	}
	ret = verify_locked(d);
	if (ret)
		goto out;
	if (!pas_in_reset(d)) {
		session_failed(d, "a PA not in reset at open", -EIO);
		ret = -EIO;
		goto out;
	}
	fill_startup(&d->msg, dir, false);
	ret = roc1_audio_cmd(&d->ipc, ROC1_AMSG_VBC_CTL, ROC1_VBC_FUNC_STARTUP, 0, dir,
			     &d->msg, sizeof(d->msg));
	dev_info(d->dev, "%s STARTUP %s %d skipped=%u boot_ok=%u discarded=%u\n", dir_name[dir],
		 ret ? "FAILED" : "ack", ret, d->ipc.skipped, d->ipc.boot_ok, d->ipc.discarded);
	if (ret) {
		session_failed(d, "STARTUP", ret);
		goto out;
	}
	d->active = dir;
	d->opens[dir]++;
	d->triggered = d->shutdown_acked = d->vbc_idle = false;
out:
	mutex_unlock(&d->lock);
	return ret;
}

static int scene_start(struct daily *d, int dir)
{
	int ret;

	/* vbc_dsp_func_trigger(id, stream, up): no reply in the vendor either. */
	ret = roc1_audio_notify(&d->ipc, ROC1_AMSG_VBC_CTL, ROC1_VBC_FUNC_HW_TRIGGER,
				0, dir, 1, 0);
	dev_info(d->dev, "%s HW_TRIGGER up %s %d\n", dir_name[dir], ret ? "FAILED" : "posted", ret);
	if (ret)
		session_failed(d, "HW_TRIGGER", ret);
	else
		d->triggered = true;
	return ret;
}

/* The VBC state was read by the caller while the DSP still runs the scene. */
static void scene_close(struct daily *d, int dir, bool vbc_idle)
{
	int ret;

	mutex_lock(&d->lock);
	if (d->active != dir) {
		mutex_unlock(&d->lock);
		return;
	}
	d->vbc_idle = vbc_idle;
	fill_startup(&d->msg, dir, true);
	ret = roc1_audio_cmd(&d->ipc, ROC1_AMSG_VBC_CTL, ROC1_VBC_FUNC_SHUTDOWN, 0, dir,
			     &d->msg, sizeof(d->msg));
	d->shutdown_acked = !ret;
	dev_info(d->dev, "%s SHUTDOWN %s %d skipped=%u boot_ok=%u discarded=%u\n", dir_name[dir],
		 ret ? "FAILED" : "ack", ret, d->ipc.skipped, d->ipc.boot_ok, d->ipc.discarded);
	if (ret)
		session_failed(d, "SHUTDOWN", ret);
	if (dir == PLAY) {
		/* Before the DAPM power-down: both PAs back in reset, one arm per stream. */
		pas_off(d);
		d->pa_sel = d->tone_sel = 0;
		roc1_sc2730_set_unmute(d->child[C_CODEC], false);
	}
	d->active = NONE;
	d->pending = dir;
	mutex_unlock(&d->lock);
}

/* --- playback: the roc1_ap01 ops of the VBC AP01 DAI ----------------------- */

static int ap_open(struct roc1_ap01 *ap)
{
	return scene_open(container_of(ap, struct daily, ap), PLAY);
}

/* At START, before any FIFO or request enable. */
static int ap_check(struct roc1_ap01 *ap)
{
	struct daily *d = container_of(ap, struct daily, ap);
	unsigned int sel = d->pa_sel;
	int ret;

	ret = roc1_sc2730_route_check(d->child[C_CODEC]);
	if (ret)
		return ret;
	if (d->tone_sel != sel) {
		dev_err(d->dev, "START refused: tone %s, PA %s\n", side_text[d->tone_sel], side_text[sel]);
		return -EPERM;
	}
	if (!sel)
		return pas_in_reset(d) ? 0 : -EIO;
	if (jingpad_aw87519_in_reset(d->pa[sel - 1]) || !jingpad_aw87519_in_reset(d->pa[2 - sel])) {
		dev_err(d->dev, "START refused: %s PA not the only one enabled\n", side_text[sel]);
		return -EIO;
	}
	dev_info(d->dev, "START: %s PA enabled, the other in reset; tone on lane %u\n",
		 side_text[sel], sel - 1);
	return 0;
}

static int ap_start(struct roc1_ap01 *ap)
{
	return scene_start(container_of(ap, struct daily, ap), PLAY);
}

static void ap_close(struct roc1_ap01 *ap)
{
	struct daily *d = container_of(ap, struct daily, ap);
	u32 aud_en = readl(ap->base + VBC_AUD_EN), dma_en = readl(ap->base + VBC_DMA_EN);
	bool idle = !(aud_en & VBC_PLY_FIFO_EN) && !(dma_en & VBC_DA01_EN);

	dev_info(d->dev, "close vbc aud_en=%08x dma_en=%08x %s\n", aud_en, dma_en,
		 idle ? "idle" : "ACTIVE");
	scene_close(d, PLAY, idle);
}

/* --- capture: the roc1_mic_vbc ops of the VBC AP01 record DAI -------------- */

static int vbc_open(struct roc1_mic_vbc *v)
{
	return scene_open(container_of(v, struct daily, vbc), CAP);
}

static int vbc_check(struct roc1_mic_vbc *v)
{
	struct daily *d = container_of(v, struct daily, vbc);

	return pas_in_reset(d) ? roc1_sc2730_adc_route_check(d->child[C_CODEC_C]) : -EIO;
}

static int vbc_start(struct roc1_mic_vbc *v)
{
	return scene_start(container_of(v, struct daily, vbc), CAP);
}

/* As roc1-mic.c: the AD SRC off and the record FIFOs cleared, read back. */
static void vbc_close(struct roc1_mic_vbc *v)
{
	struct daily *d = container_of(v, struct daily, vbc);
	u32 aud_en, dma_en;
	bool idle;

	writel(readl(v->base + VBC_AUD_EN) & ~VBC_RCD_SRC_EN, v->base + VBC_AUD_EN);
	writel(readl(v->base + VBC_AUD_CLR) | VBC_RCD_CLEAR, v->base + VBC_AUD_CLR);
	aud_en = readl(v->base + VBC_AUD_EN);
	dma_en = readl(v->base + VBC_DMA_EN);
	idle = !(aud_en & (VBC_RCD_FIFO_EN | VBC_RCD_SRC_EN)) && !(dma_en & VBC_AD01_EN);
	dev_info(d->dev, "capture close vbc aud_en=%08x dma_en=%08x %s\n", aud_en, dma_en,
		 idle ? "idle" : "ACTIVE");
	scene_close(d, CAP, idle);
}

/* --- card: endpoints, the PA event and the two controls --------------------- */

static int ext_spk_event(struct snd_soc_dapm_widget *w, struct snd_kcontrol *k, int event)
{
	struct daily *d = container_of(snd_soc_dapm_to_card(w->dapm), struct daily, card);
	unsigned int sel = d->pa_sel;
	int ret;

	if (SND_SOC_DAPM_EVENT_OFF(event)) {
		pas_off(d);
		return 0;
	}
	if (!sel)
		return 0;
	/* A PA only for a tone stream on its own side (ap_check refuses the rest). */
	if (d->tone_sel != sel) {
		dev_err(d->dev, "Ext Spk on: %s PA not enabled: tone %s\n", side_text[sel],
			side_text[d->tone_sel]);
		return 0;
	}
	ret = jingpad_aw87519_enable(d->pa[sel - 1]);
	dev_info(d->dev, "Ext Spk on: %s PA enable %d\n", side_text[sel], ret);
	if (ret)
		pas_off(d);
	return ret;
}

static const struct snd_soc_dapm_widget card_widgets[] = {
	SND_SOC_DAPM_SPK("Ext Spk", ext_spk_event),
	SND_SOC_DAPM_MIC("Mic Jack", NULL),
	SND_SOC_DAPM_MIC("Aux Mic Jack", NULL),
};

static const struct snd_soc_dapm_route card_routes[] = {
	{ "Ext Spk", NULL, "HP Pin" },		/* vendor sprd-audio-card,routing */
	{ "MIC Pin", NULL, "Mic Jack" },
	{ "MIC2 Pin", NULL, "Aux Mic Jack" },
};

/* Card controls: private_value 0 is "Speaker PA", 1 is "Speaker Tone". */
static int side_info(struct snd_kcontrol *k, struct snd_ctl_elem_info *uinfo)
{
	return snd_ctl_enum_info(uinfo, 1, ARRAY_SIZE(side_text), side_text);
}

static int side_get(struct snd_kcontrol *k, struct snd_ctl_elem_value *v)
{
	struct daily *d = container_of(snd_kcontrol_chip(k), struct daily, card);

	mutex_lock(&d->lock);
	v->value.enumerated.item[0] = k->private_value == 0 ? d->pa_sel : d->tone_sel;
	mutex_unlock(&d->lock);
	return 0;
}

/* Only while no stream is open; each selects for the next playback stream. */
static int side_put(struct snd_kcontrol *k, struct snd_ctl_elem_value *v)
{
	struct daily *d = container_of(snd_kcontrol_chip(k), struct daily, card);
	unsigned int item = v->value.enumerated.item[0], *sel;
	bool tone = k->private_value == 1;
	int ret = 0;

	if (item >= ARRAY_SIZE(side_text))
		return -EINVAL;
	mutex_lock(&d->lock);
	sel = tone ? &d->tone_sel : &d->pa_sel;
	if (d->failed || !d->registered)
		ret = -EIO;
	else if (d->active != NONE)
		ret = -EBUSY;
	else if (tone)
		ret = roc1_daily_pcm_set_tone(d->child[C_PCM], (int)item - 1);
	if (!ret && *sel != item) {
		*sel = item;
		if (tone)
			roc1_sc2730_set_unmute(d->child[C_CODEC], item != 0);
		dev_info(d->dev, "%s %s for the next playback stream\n",
			 tone ? "Speaker Tone" : "Speaker PA", side_text[item]);
		ret = 1;
	}
	mutex_unlock(&d->lock);
	return ret;
}

static const struct snd_kcontrol_new card_controls[] = {
	{ .iface = SNDRV_CTL_ELEM_IFACE_MIXER, .name = "Speaker PA", .info = side_info,
	  .get = side_get, .put = side_put, .private_value = 0 },
	{ .iface = SNDRV_CTL_ELEM_IFACE_MIXER, .name = "Speaker Tone", .info = side_info,
	  .get = side_get, .put = side_put, .private_value = 1 },
};

static void set_link(struct daily *d, int dir)
{
	static const char *const cpu_dai[] = { ROC1_AP01_DAI, ROC1_MIC_VBC_DAI };
	static const char *const codec_dai[] = { ROC1_SC2730_DAI, ROC1_MIC_CODEC_DAI };
	static const char *const name[] = { "Normal AP01 to SC2730", "Normal AP01 capture from SC2730" };
	static const char *const stream[] = { ROC1_AP01_STREAM, ROC1_MIC_STREAM };
	struct snd_soc_dai_link *l = &d->links[dir];
	struct snd_soc_dai_link_component *c = d->dlc[dir];

	c[0].of_node = d->child[dir == PLAY ? C_VBC : C_VBC_C]->of_node;
	c[0].dai_name = cpu_dai[dir];
	c[1].of_node = d->child[dir == PLAY ? C_CODEC : C_CODEC_C]->of_node;
	c[1].dai_name = codec_dai[dir];
	c[2].of_node = d->child[dir == PLAY ? C_PCM : C_PCM_C]->of_node;
	l->name = name[dir];
	l->stream_name = stream[dir];
	l->cpus = &c[0];
	l->num_cpus = 1;
	l->codecs = &c[1];
	l->num_codecs = 1;
	l->platforms = &c[2];
	l->num_platforms = 1;
	l->playback_only = dir == PLAY;
	l->capture_only = dir == CAP;
	l->nonatomic = 1;
	l->ignore_pmdown_time = 1;
}

static int register_card(struct daily *d)
{
	set_link(d, PLAY);
	set_link(d, CAP);
	d->card.dev = d->dev;
	d->card.owner = THIS_MODULE;
	d->card.name = ROC1_DAILY_CARD;
	d->card.dai_link = d->links;
	d->card.num_links = ARRAY_SIZE(d->links);
	d->card.dapm_widgets = card_widgets;
	d->card.num_dapm_widgets = ARRAY_SIZE(card_widgets);
	d->card.dapm_routes = card_routes;
	d->card.num_dapm_routes = ARRAY_SIZE(card_routes);
	d->card.fully_routed = true;
	d->card.controls = card_controls;
	d->card.num_controls = ARRAY_SIZE(card_controls);
	return snd_soc_register_card(&d->card);
}

/* --- session start ----------------------------------------------------------- */

static int set_checked(struct regmap *map, u32 reg, u32 mask, u32 bits)
{
	u32 value;
	int ret = regmap_update_bits(map, reg, mask, bits);

	if (!ret)
		ret = regmap_read(map, reg, &value);
	return ret ?: ((value & mask) == bits ? 0 : -EIO);
}

/* As stage mic: no HP, receiver or PA driver, mic bias or ADC on at entry.
 * With the analog register block off nothing is driven.
 */
static int codec_entry_quiet(struct daily *d)
{
	u32 module, cdc10, cdc14, pmu1, cdc0, dcl1;
	int ret;

	ret = regmap_read(d->adi, 0x1808, &module);
	if (ret)
		return ret;
	if (!(module & BIT(4))) {
		dev_info(d->dev, "codec entry: analog block off\n");
		return 0;
	}
	ret = regmap_read(d->adi, 0x109c, &cdc10) ?: regmap_read(d->adi, 0x10ac, &cdc14) ?:
	      regmap_read(d->adi, 0x1004, &pmu1) ?: regmap_read(d->adi, 0x1074, &cdc0) ?:
	      regmap_read(d->adi, 0x1100, &dcl1);
	if (ret)
		return ret;
	dev_info(d->dev, "codec entry: cdc10=%04x cdc14=%04x pmu1=%04x cdc0=%04x dcl1=%04x\n",
		 cdc10, cdc14, pmu1, cdc0, dcl1);
	return (cdc10 & GENMASK(3, 0)) || (cdc14 & (BIT(6) | BIT(5))) ||
	       (pmu1 & GENMASK(2, 0)) || (cdc0 & GENMASK(11, 4)) ? -EBUSY : 0;
}

static int populate(struct daily *d)
{
	struct device_node *np;
	struct platform_device *pdev;
	int i, ret;

	/* Provider before consumer: the DMA probe enables both gates. */
	np = of_get_compatible_child(d->dev->of_node, "sprd,roc1-audcpahb-gate");
	pdev = np ? of_platform_device_create(np, NULL, d->dev) : NULL;
	of_node_put(np);
	if (!pdev || !device_is_bound(&pdev->dev)) {
		dev_err(d->dev, "audcpahb gate not bound\n");
		return -ENODEV;
	}
	dev_info(d->dev, "audcpahb gate bound after access grant\n");
	/* The child drivers are registered before this one: each child binds
	 * inside of_platform_populate, so no wait_for_device_probe (it would
	 * wait for this probe).
	 */
	ret = of_platform_populate(d->dev->of_node, NULL, NULL, d->dev);
	if (ret)
		return ret;
	for (i = 0; i < C_NR; i++) {
		np = of_get_compatible_child(d->dev->of_node, child_compat[i]);
		pdev = np ? of_find_device_by_node(np) : NULL;
		of_node_put(np);
		if (!pdev || !device_is_bound(&pdev->dev)) {
			dev_err(d->dev, "%s child not bound\n", child_compat[i]);
			return -ENODEV;
		}
		d->child[i] = &pdev->dev;
	}
	return 0;
}

/* Runs inside the cold start, DSP held in reset, rings read back zero. */
static int bind_receiver(struct device *dev, void *arg)
{
	struct daily *d = arg;
	int ret = roc1_audio_open(&d->ipc, dev);

	dev_info(dev, "core 5 receiver %s %d before release\n", ret ? "FAILED" : "bound", ret);
	return ret;
}

static int start_session(struct daily *d)
{
	const struct firmware *fw;
	void __iomem *shared;
	u16 efuse;
	u32 cp_short;
	int ret;

	ret = codec_entry_quiet(d);
	if (ret)
		return ret;
	ret = nvmem_cell_read_u16(d->dev, "neg_cp_efuse", &efuse);
	if (ret)
		return ret;
	d->neg_cp = efuse;
	dev_info(d->dev, "neg_cp_efuse=%04x neg_hv=%u\n", efuse, ((efuse >> 7) & 0xff) * 162 / 165);
	if (!((efuse >> 7) & 0xff))
		return -EINVAL;
	shared = devm_ioremap(d->dev, 0x87780000, 0xe10);
	if (!shared)
		return -ENOMEM;
	d->ipc.cmd = shared;
	d->ipc.ring = shared + 0x400;
	d->ipc.reply_ms = 3000;	/* vendor CMD_SEND_TIMEOUT per receive; no repeat */
	ret = request_firmware_direct(&fw, "roc1-agdsp.bin", d->dev);
	if (ret)
		return ret;
	d->powered = true;	/* from here on nothing is released */
	ret = roc1_agdsp_cold_start(d->dev, fw, bind_receiver, d);
	release_firmware(fw);
	if (ret)
		return ret;
	ret = roc1_audio_boot_reply(&d->ipc);
	if (ret < 0)
		return ret;
	dev_info(d->dev, "BOOT_OK doorbell consumed; queued %d\n", ret);
	ret = roc1_audio_first_wake(&d->ipc, d->aon, d->pmu);
	if (ret)
		return ret;
	dev_info(d->dev, "AP access granted\n");
	ret = set_checked(d->agcp, AGCP_EXT_ACC_AG_SEL, AG_IIS0_EXT_SEL | AG_IIS1_EXT_SEL,
			  AG_IIS0_EXT_SEL | AG_IIS1_EXT_SEL);
	dev_info(d->dev, "ag_iis0_ext_sel and ag_iis1_ext_sel %d\n", ret);
	if (ret)
		return ret;
	ret = roc1_sc2730_cp_short_check(d->adi, &cp_short);
	dev_info(d->dev, "cp short check %d stat=%u\n", ret, cp_short);
	if (ret || cp_short)
		return ret ?: -EIO;
	ret = populate(d);
	if (ret)
		return ret;
	ret = register_card(d);
	if (ret)
		return ret;
	d->registered = true;
	dev_info(d->dev, "daily audio card registered; PAs in reset\n");
	return 0;
}

/* --- sysfs: state and the teardown check ------------------------------------ */

static ssize_t state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct daily *d = dev_daily(dev);
	ssize_t n;

	mutex_lock(&d->lock);
	n = sysfs_emit(buf, "%s active %s pending %s opens %u/%u verified %u/%u pa %s tone %s pas %s\n",
		       d->failed ? "failed" : d->registered ? "registered" : "no-card",
		       d->active == NONE ? "none" : dir_name[d->active],
		       d->pending == NONE ? "none" : dir_name[d->pending],
		       d->opens[PLAY], d->opens[CAP], d->verified[PLAY], d->verified[CAP],
		       side_text[d->pa_sel], side_text[d->tone_sel],
		       pas_in_reset(d) ? "reset" : "NOT-RESET");
	mutex_unlock(&d->lock);
	return n;
}
static DEVICE_ATTR_RO(state);

/* A read checks the teardown of the stream that closed last. */
static ssize_t verify_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct daily *d = dev_daily(dev);
	int dir, ret = 0;

	mutex_lock(&d->lock);
	dir = d->pending;
	if (d->active != NONE)
		ret = -EBUSY;
	else if (dir != NONE)
		ret = verify_locked(d);
	mutex_unlock(&d->lock);
	if (ret == -EBUSY)
		return sysfs_emit(buf, "verify busy: a stream is open\n");
	if (dir == NONE)
		return sysfs_emit(buf, "verify none%s\n", d->failed ? " (failed)" : "");
	return sysfs_emit(buf, "verify %s %s %d\n", dir_name[dir], ret ? "FAIL" : "PASS", ret);
}
static DEVICE_ATTR_ADMIN_RO(verify);

static struct attribute *daily_attrs[] = { &dev_attr_state.attr, &dev_attr_verify.attr, NULL };
ATTRIBUTE_GROUPS(daily);

static struct device *pa_device(struct device *dev, int i)
{
	struct device_node *np = of_parse_phandle(dev->of_node, "jingpad,speaker-pas", i);
	struct i2c_client *client = np ? of_find_i2c_device_by_node(np) : NULL;

	of_node_put(np);
	return client ? &client->dev : NULL;
}

/* Every lookup first; the session start is the first hardware access. */
static int daily_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np;
	struct daily *d;
	int i, ret;

	d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	d->dev = dev;
	d->active = d->pending = NONE;
	mutex_init(&d->lock);
	d->pmu = syscon_regmap_lookup_by_phandle(dev->of_node, "pmu");
	d->aon = syscon_regmap_lookup_by_phandle(dev->of_node, "aon");
	d->agcp = syscon_regmap_lookup_by_phandle(dev->of_node, "agcp-ahb");
	if (IS_ERR(d->pmu) || IS_ERR(d->aon) || IS_ERR(d->agcp))
		return -ENODEV;
	np = of_parse_phandle(dev->of_node, "pmic", 0);
	d->pmic = np ? bus_find_device_by_of_node(&spi_bus_type, np) : NULL;
	of_node_put(np);
	if (!d->pmic)
		return -EPROBE_DEFER;
	d->adi = dev_get_regmap(d->pmic, NULL);
	ret = d->adi ? 0 : -EPROBE_DEFER;
	for (i = 0; !ret && i < 2; i++) {
		d->pa[i] = pa_device(dev, i);
		if (!d->pa[i] || !device_is_bound(d->pa[i]))
			ret = -EPROBE_DEFER;
		else if (!jingpad_aw87519_in_reset(d->pa[i]))
			ret = -EIO;
	}
	if (ret) {
		for (i = 0; i < 2; i++)
			put_device(d->pa[i]);
		put_device(d->pmic);
		return dev_err_probe(dev, ret, "PMIC or speaker PAs\n");
	}
	d->ap.open = ap_open;
	d->ap.check = ap_check;
	d->ap.start = ap_start;
	d->ap.close = ap_close;
	d->vbc.open = vbc_open;
	d->vbc.check = vbc_check;
	d->vbc.start = vbc_start;
	d->vbc.close = vbc_close;
	platform_set_drvdata(pdev, &d->card);
	ret = start_session(d);
	if (ret && !d->powered)
		return dev_err_probe(dev, ret, "daily audio start before the cold start\n");
	if (ret)
		session_failed(d, "session start", ret);
	/* Bound either way: after the cold start nothing is unwound. */
	return 0;
}

static const struct of_device_id daily_match[] = {
	{ .compatible = "jingpad,roc1-daily-audio" }, {}
};
static struct platform_driver daily_driver = {
	.probe = daily_probe,
	.driver = { .name = "roc1-daily-audio", .of_match_table = daily_match,
		.dev_groups = daily_groups, .suppress_bind_attrs = true },
};

/* --- the AGCP children ----------------------------------------------------- */

static struct daily *owner(struct device *dev)
{
	struct daily *d;

	if (!dev->parent || dev->parent->driver != &daily_driver.driver)
		return NULL;
	d = dev_daily(dev->parent);
	return d && d->powered ? d : NULL;
}

/* The VBC and codec registers serve both links: the capture nodes name
 * the playback node (jingpad,regs) and map the same window, shared.
 */
static void __iomem *map_regs(struct device *dev)
{
	struct device_node *np = of_parse_phandle(dev->of_node, "jingpad,regs", 0);
	struct resource res;
	int ret;

	ret = of_address_to_resource(np ?: dev->of_node, 0, &res);
	of_node_put(np);
	if (ret)
		return IOMEM_ERR_PTR(ret);
	return devm_ioremap(dev, res.start, resource_size(&res)) ?: IOMEM_ERR_PTR(-ENOMEM);
}

static int vbc_probe(struct platform_device *pdev)
{
	struct daily *d = owner(&pdev->dev);
	void __iomem *base;

	if (!d)
		return -ENODEV;
	base = map_regs(&pdev->dev);
	if (IS_ERR(base))
		return PTR_ERR(base);
	d->ap.base = base;
	return roc1_ap01_register(&pdev->dev, &d->ap);
}

static int vbc_c_probe(struct platform_device *pdev)
{
	struct daily *d = owner(&pdev->dev);
	void __iomem *base;

	if (!d)
		return -ENODEV;
	base = map_regs(&pdev->dev);
	if (IS_ERR(base))
		return PTR_ERR(base);
	d->vbc.base = base;
	return roc1_mic_vbc_register(&pdev->dev, &d->vbc);
}

static int lanes_probe(struct platform_device *pdev, const char *l, const char *r,
		       int (*reg)(struct device *, struct dma_chan *, struct dma_chan *))
{
	struct dma_chan *left, *right;
	int ret;

	if (!owner(&pdev->dev))
		return -ENODEV;
	left = dma_request_chan(&pdev->dev, l);
	if (IS_ERR(left))
		return PTR_ERR(left);
	right = dma_request_chan(&pdev->dev, r);
	if (IS_ERR(right)) {
		dma_release_channel(left);
		return PTR_ERR(right);
	}
	ret = reg(&pdev->dev, left, right);
	if (ret) {
		dma_release_channel(right);
		dma_release_channel(left);
	}
	return ret;
}

/* AP01 DA0/DA1 requests 1/2, AD0/AD1 requests 3/4 (UBports sprd-fe-dai.c). */
static int pcm_probe(struct platform_device *pdev)
{
	return lanes_probe(pdev, "normal_p_l", "normal_p_r", roc1_daily_pcm_register);
}

static int pcm_c_probe(struct platform_device *pdev)
{
	return lanes_probe(pdev, "normal_c_l", "normal_c_r", roc1_daily_mic_pcm_register);
}

static int codec_cfg(struct platform_device *pdev, struct roc1_sc2730_cfg *cfg)
{
	struct daily *d = owner(&pdev->dev);

	if (!d)
		return -ENODEV;
	cfg->dig = map_regs(&pdev->dev);
	if (IS_ERR(cfg->dig))
		return PTR_ERR(cfg->dig);
	cfg->adi = d->adi;
	cfg->agcp = d->agcp;
	cfg->neg_cp_efuse = d->neg_cp;
	return 0;
}

static int codec_probe(struct platform_device *pdev)
{
	struct roc1_sc2730_cfg cfg = {};

	return codec_cfg(pdev, &cfg) ?: roc1_sc2730_codec_register(&pdev->dev, &cfg);
}

static int codec_c_probe(struct platform_device *pdev)
{
	struct roc1_sc2730_cfg cfg = {};

	return codec_cfg(pdev, &cfg) ?: roc1_sc2730_adc_register(&pdev->dev, &cfg);
}

#define CHILD_DRIVER(fn, drvname, compat)					\
	static const struct of_device_id fn##_match[] = {			\
		{ .compatible = compat }, {}					\
	};									\
	static struct platform_driver fn##_driver = {				\
		.probe = fn##_probe,						\
		.driver = { .name = drvname, .of_match_table = fn##_match,	\
			    .suppress_bind_attrs = true },			\
	}
CHILD_DRIVER(vbc, "roc1-daily-vbc", "jingpad,roc1-daily-vbc");
CHILD_DRIVER(vbc_c, "roc1-daily-vbc-capture", "jingpad,roc1-daily-vbc-capture");
CHILD_DRIVER(pcm, "roc1-daily-pcm", "jingpad,roc1-daily-pcm");
CHILD_DRIVER(pcm_c, "roc1-daily-pcm-capture", "jingpad,roc1-daily-pcm-capture");
CHILD_DRIVER(codec, "roc1-daily-codec", "jingpad,roc1-daily-codec");
CHILD_DRIVER(codec_c, "roc1-daily-codec-capture", "jingpad,roc1-daily-codec-capture");

/* Children first: each binds while the owner's probe populates it. */
static struct platform_driver *const drivers[] = {
	&vbc_driver, &vbc_c_driver, &pcm_driver, &pcm_c_driver, &codec_driver,
	&codec_c_driver, &daily_driver,
};

/* No module_exit: once the DSP runs, the module stays for the boot. */
static int __init daily_init(void)
{
	return platform_register_drivers(drivers, ARRAY_SIZE(drivers));
}
module_init(daily_init);

MODULE_DESCRIPTION("JingPad A1 daily audio: AGDSP cold start, AP01 playback and capture, speaker PAs");
MODULE_LICENSE("GPL");
