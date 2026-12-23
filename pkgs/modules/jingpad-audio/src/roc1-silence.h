/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ROC1_SILENCE_H
#define ROC1_SILENCE_H
#include <linux/regmap.h>

struct device;

/* The owner holds the AGDSP access reference for every codec access. */
struct roc1_sc2730_cfg {
	struct regmap *adi;	/* SC2730 parent ADI regmap */
	void __iomem *dig;	/* AGCP codec digital, 0x33750000 */
	struct regmap *agcp;	/* AUDCP AHB syscon, 0x335e0000 */
	u32 neg_cp_efuse;	/* raw "neg_cp_efuse" cell */
};

/* Vendor probe-time analog reset and CP short check. *stat: 0 none. */
int roc1_sc2730_cp_short_check(struct regmap *adi, u32 *stat);
int roc1_sc2730_codec_register(struct device *dev, const struct roc1_sc2730_cfg *cfg);
/* Before START: the powered muted route; 0 or -EIO. */
int roc1_sc2730_route_check(struct device *dev);
/* After close: every playback-path bit off; 0 or -EIO. */
int roc1_sc2730_idle_check(struct device *dev);

/* Card DAI names, one link. */
#define ROC1_SC2730_DAI	"roc1-sc2730-ap01"
#define ROC1_AP01_DAI	"roc1-normal-ap01"
#define ROC1_AP01_STREAM "AP01 Silence"
#endif
