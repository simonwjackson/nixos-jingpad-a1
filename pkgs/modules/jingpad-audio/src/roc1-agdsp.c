// SPDX-License-Identifier: GPL-2.0-only
/* ROC1 AGDSP firmware and boot-register operations. */
#include <crypto/sha2.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/syscon.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include "roc1-agdsp.h"
#include "roc1-audio-ipc.h"

int roc1_agdsp_load(const struct resource *ram, const struct firmware *fw)
{
	static const u8 expected[] = {
		0x03, 0xe6, 0xae, 0x98, 0x1a, 0x9e, 0x84, 0x9d, 0x14, 0xa9, 0x5c, 0x32, 0x13, 0x9b, 0x4b, 0x9b,
		0x72, 0xff, 0xc3, 0xc0, 0xbd, 0x0f, 0xc5, 0xb6, 0x12, 0x17, 0x08, 0x3b, 0x9b, 0x9b, 0x6b, 0x7e,
	};
	u8 digest[SHA256_DIGEST_SIZE], buf[256];
	void __iomem *dst;
	size_t off;
	int ret = 0;

	if (!ram || ram->start != 0x89000000 || resource_size(ram) != 0x600000 ||
	    !fw || fw->size != resource_size(ram))
		return -EINVAL;
	sha256(fw->data, fw->size, digest);
	if (memcmp(digest, expected, sizeof(digest)))
		return -EBADMSG;
	dst = ioremap_wc(ram->start, fw->size);
	if (!dst)
		return -ENOMEM;
	memcpy_toio(dst, fw->data, fw->size);
	wmb();
	for (off = 0; off < fw->size; off += sizeof(buf)) {
		memcpy_fromio(buf, dst + off, sizeof(buf));
		if (memcmp(buf, fw->data + off, sizeof(buf))) {
			ret = -EIO;
			break;
		}
	}
	iounmap(dst);
	return ret;
}

/* e81d25a48 sprd_audcp_boot.c:start_store, roc1.dtsi:audiocp_boot.
 * No vendor waits between these RMWs. Check the complete word each time;
 * a failed comparison is an abort, never a request to restore an old word.
 */
static int update_checked(struct regmap *map, u32 reg, u32 mask, u32 bits)
{
	u32 before, after;
	int ret;

	ret = regmap_read(map, reg, &before);
	if (ret)
		return ret;
	ret = regmap_update_bits(map, reg, mask, bits);
	if (ret)
		return ret;
	ret = regmap_read(map, reg, &after);
	if (ret)
		return ret;
	return after == ((before & ~mask) | (bits & mask)) ? 0 : -EIO;
}

/* BOOT_OK is produced in reserved DDR. For this one-reply trial poll
 * the producer index: no shared mailbox FIFO dequeue, IRQ or wake mail.
 * halted, when set, runs once with both resets asserted, the firmware
 * verified and the communication areas read back zero, before any release
 * step. A nonzero return aborts with the DSP still in reset.
 */
int roc1_agdsp_cold_start(struct device *dev, const struct firmware *fw,
			  roc1_agdsp_halted_fn halted, void *arg)
{
	struct device_node *np = dev->of_node, *mem;
	struct regmap *pmu = syscon_regmap_lookup_by_phandle(np, "pmu");
	struct regmap *aon = syscon_regmap_lookup_by_phandle(np, "aon");
	struct resource ram;
	void __iomem *iram, *shared, *ring;
	u32 sel, value, i;
	int ret;
	const struct { struct regmap *map; u32 reg, mask, bits; } steps[] = {
		{ pmu, 0x6b0, 0x7ff, 0 },
		{ pmu, 0xb0, BIT(10), BIT(10) }, { pmu, 0xb0, BIT(9), BIT(9) },
		{ pmu, 0x60, BIT(25), 0 }, { pmu, 0x5c, BIT(24), 0 },
		{ pmu, 0xcc, BIT(4), 0 }, { aon, 0x78, 0xffff, 0x9620 },
		{ aon, 0x140, U32_MAX, 0x44800040 }, { aon, 0x144, 1, 1 },
		{ pmu, 0xb0, BIT(10), 0 }, { pmu, 0xb0, BIT(9), 0 },
	};
	/* 0xd4 SLEEP_STATUS: bits 20-23 are SP_SYS_SLP_STATUS, which reads 0
	 * while jingpad-sensorhub runs the PM_SYS CM4. Every
	 * other bit stays exact.
	 */
	const struct { u32 reg, mask, expected; } entry[] = {
		{ 0xb0, U32_MAX, 7 }, { 0x6b0, U32_MAX, 0x3fb }, { 0x58c, U32_MAX, 0x70707 },
		{ 0xd4, ~(u32)GENMASK(23, 20), 0x06000006 },
	};

	if (IS_ERR(pmu) || IS_ERR(aon))
		return -ENODEV;
	mem = of_parse_phandle(np, "memory-region", 0);
	ret = !mem || !of_property_read_bool(mem, "no-map") || of_address_to_resource(mem, 0, &ram);
	of_node_put(mem);
	if (ret || ram.start != 0x89000000 || resource_size(&ram) != 0x600000)
		return -EINVAL;
	mem = of_parse_phandle(np, "memory-region", 1);
	{
		struct resource comm;

		ret = !mem || !of_property_read_bool(mem, "no-map") || of_address_to_resource(mem, 0, &comm) ||
			comm.start != 0x87700000 || resource_size(&comm) != 0x100000;
	}
	of_node_put(mem);
	if (ret)
		return -EINVAL;
	iram = devm_ioremap(dev, 0xa400, 0x1000);
	shared = devm_ioremap(dev, 0x87780000, 0xe10);
	if (!iram || !shared)
		return -ENOMEM;
	ring = shared + 0x400;
	for (i = 0; i < ARRAY_SIZE(entry); i++) {
		ret = regmap_read(pmu, entry[i].reg, &value);
		if (!ret && entry[i].reg == 0xd4)
			dev_info(dev, "pmu entry d4=%08x sp_sys=%u masked=%08x want=%08x\n",
				 value, (value >> 20) & 0xf,
				 value & entry[i].mask, entry[i].expected);
		if (ret || (value & entry[i].mask) != entry[i].expected)
			return ret ?: -EBUSY;
	}
	for (i = 0; i < ARRAY_SIZE(steps); i++) {
		ret = regmap_read(pmu, 0x6b0, &sel);
		if (ret || sel != (i ? 0 : 0x3fb))
			return ret ?: -EIO;
		ret = update_checked(steps[i].map, steps[i].reg, steps[i].mask, steps[i].bits);
		if (ret)
			return ret;
		ret = regmap_read(pmu, 0x6b0, &value);
		if (!i && !ret)
			dev_info(dev, "selector entry=%08x post=%08x mask=000007ff\n", sel, value);
		if (ret || value)
			return ret ?: -EIO;
		if (i == 2) { /* both reset assertions read back, domains still OFF */
			ret = regmap_read(pmu, 0xb0, &value);
			if (ret || value != 0x607)
				return ret ?: -EIO;
			ret = roc1_agdsp_load(&ram, fw);
			if (ret)
				return ret;
			memset_io(iram, 0, 0x1000);
			memset_io(shared, 0, 0xe10);
			wmb();
			for (value = 0; value < 0xe10; value += 4)
				if (readl(shared + value))
					return -EIO;
			ret = halted ? halted(dev, arg) : 0;
			if (ret)
				return ret;
		}
	}
	ret = readl_poll_timeout(ring + 0xa0c, value, value, 10, 100000);
	if (ret || value != 1 || readl(ring + 0xa08) || readl(ring + 0xa04) ||
	    readl(ring + 0xa00) || readl(ring + 0x500) != 0xbeeebeee ||
	    readl(ring + 0x504) != 0xbeee)
		return ret ?: -EPROTO;
	ret = regmap_read(pmu, 0x6b0, &sel);
	if (ret || sel)
		return ret ?: -EIO;
	dev_info(dev, "cold BOOT_OK rx_wr=1 selector=%08x\n", sel);
	return 0;
}
