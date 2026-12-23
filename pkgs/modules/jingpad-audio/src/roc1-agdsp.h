/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ROC1_AGDSP_H
#define ROC1_AGDSP_H
#include <linux/firmware.h>
#include <linux/ioport.h>
#include <linux/regmap.h>

/* Caller owns a no-map reservation exclusively, DSP positively held in reset. */
int roc1_agdsp_load(const struct resource *ram, const struct firmware *fw);
/* The Stage A sequence. dev needs pmu, aon and both memory-region
 * phandles. Returns 0 only after a fresh BOOT_OK record in RX slot 0.
 * halted (may be NULL) runs while the DSP is held in reset with cleared
 * rings, before the release: the place to bind the core 5 receiver.
 */
struct device;
typedef int (*roc1_agdsp_halted_fn)(struct device *dev, void *arg);
int roc1_agdsp_cold_start(struct device *dev, const struct firmware *fw,
			  roc1_agdsp_halted_fn halted, void *arg);
#endif
