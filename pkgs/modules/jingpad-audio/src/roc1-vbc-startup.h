/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ROC1_VBC_STARTUP_H
#define ROC1_VBC_STARTUP_H
/* Layout of struct sprd_vbc_stream_startup_shutdown, UBports e81d25a48
 * sound/soc/sprd/dai/vbc/v4/vbc-phy-v4.h. Every vendor enum is a 4-byte
 * int. Sizes and offsets were measured from that header with GCC; the
 * asserts below pin them. The DSP firmware reads this from 0x87780000.
 */
#include <linux/build_bug.h>
#include <linux/stddef.h>
#include <linux/types.h>

struct vbc_id_val { u32 id, val; };
struct vbc_mdg { u32 reload, id, mute, step; };
struct vbc_smthdg { u32 reload, id, left, right, step_id, step; };
struct vbc_mixerdg { u32 reload, id, main_id, main_l, main_r, mix_id, mix_l, mix_r; };
struct vbc_mixer { u32 reload, id, type; };

struct roc1_vbc_startup {
	char name[32];			/* snd_pcm_stream_info */
	u32 scene, stream;
	u32 dac_id, adc_id, ref_adc_id;	/* snd_pcm_startup_paras */
	struct vbc_id_val adc_source[4];
	struct vbc_id_val dac_out[2];
	struct vbc_id_val mux_tx[3];
	struct vbc_id_val mux_rx[4];
	struct vbc_id_val iis_do[5];
	struct vbc_id_val tx_wd[3];
	struct vbc_id_val tx_lr_mod[3];
	struct vbc_id_val rx_wd[4];
	struct vbc_id_val rx_lr_mod[4];
	u32 loopback[4];		/* type, voice_fmt, amr_rate, loop_mode */
	u32 iis_master_reload, iis_master_enable;
	struct vbc_mdg mdg[4];
	struct vbc_smthdg smthdg[1];
	struct vbc_mixerdg mixerdg[2];
	u32 mixerdg_step;
	struct vbc_mixer mixer[5];
	s32 sbcenc[7];
	s32 ivs_enable, ivs_adc_id;
	struct vbc_id_val mst_sel[4];
	u16 voice_record_type;
};

#define P(f) (offsetof(struct roc1_vbc_startup, f) - 40)
static_assert(sizeof(struct roc1_vbc_startup) == 620);
static_assert(P(adc_source) == 12 && P(dac_out) == 44 && P(mux_tx) == 60);
static_assert(P(mux_rx) == 84 && P(iis_do) == 116 && P(tx_wd) == 156);
static_assert(P(tx_lr_mod) == 180 && P(rx_wd) == 204 && P(rx_lr_mod) == 236);
static_assert(P(loopback) == 268 && P(iis_master_reload) == 284 && P(mdg) == 292);
static_assert(P(smthdg) == 356 && P(mixerdg) == 380 && P(mixerdg_step) == 444);
static_assert(P(mixer) == 448 && P(sbcenc) == 508 && P(ivs_enable) == 536);
static_assert(P(mst_sel) == 544 && P(voice_record_type) == 576);
#undef P
#endif
