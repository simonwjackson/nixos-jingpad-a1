// SPDX-License-Identifier: GPL-2.0-only
/* SC2355 cold PCIe loader. See the vendor's wcn_boot.c and pcie.c. */
#include <crypto/sha2.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/unaligned.h>
#include "edma.h"
#include "transport.h"

#define WCN_FW "jingpad/sc2355/wcnmodem.bin"
#define RESET 0x88288
#define SYNC 0x1f0bb0
#define IMAGE 0x100000
#define BYTES 0xf0c00

static bool cold_load;
static unsigned int stage;
module_param(stage, uint, 0400);
MODULE_PARM_DESC(stage, "0 loader only; 1 SYNC_VERSION; 2 board INI; 3 station; 4 bounded scan; 5 station traffic; 6 isolated BT HCI trial; 7 BT adapter; 8 independent WLAN and BT");
static bool prepare_rings;
module_param(prepare_rings, bool, 0400);
MODULE_PARM_DESC(prepare_rings, "Allocate host command rings after cold ready, without starting DMA");
module_param(cold_load, bool, 0400);
MODULE_PARM_DESC(cold_load, "Authorize one cold, master-off firmware load");

static int master_off(struct pci_dev *p)
{
	u16 cmd;

	if (pci_read_config_word(p, PCI_COMMAND, &cmd) || cmd == 0xffff ||
	    (cmd & PCI_COMMAND_MASTER))
		return -EBUSY;
	return 0;
}

static int put32(void __iomem *addr, u32 v)
{
	writel(v, addr);
	return readl(addr) == v ? 0 : -EIO;
}

static int inbound(void __iomem *atu, unsigned int bar, u32 target)
{
	void __iomem *r = atu + 0x10100 + bar * 0x100;

	if (put32(r + 4, 0) || put32(r + 0x14, target) || put32(r + 0x18, 0) ||
	    put32(r, 0) || put32(r + 0x10, 0xffffff) ||
	    put32(r + 4, 0xc0000000 | (bar << 8)))
		return -EIO;
	return 0;
}

static int boot(struct pci_dev *p, void __iomem *regs, void __iomem *ram,
		void __iomem *atu, const struct firmware *fw)
{
	unsigned int i;
	u32 v, last = 0;

	if (inbound(atu, 0, 0x40000000) || inbound(atu, 2, 0x40800000) ||
	    readl(ram + 0x3c208) != 0x23550003)
		return -ENODEV;
	/* Reject live CP. The measured cold part arrived held, not running. */
	if (readl(regs + RESET) != 1 || master_off(p))
		return -EBUSY;
	if (put32(atu + 0x10314, 0x40400000))
		return -EIO;
	for (i = 0; i < BYTES; i += 4)
		writel_relaxed(get_unaligned_le32(fw->data + i), ram + IMAGE + i);
	/* Drain posted writes on the same endpoint before the comparison. */
	readl(ram + IMAGE + BYTES - 4);
	for (i = 0; i < BYTES; i += 4)
		if (readl(ram + IMAGE + i) != get_unaligned_le32(fw->data + i)) {
			dev_err(&p->dev, "RAM verify failed at %#x\n", i);
			return -EIO;
		}
	if (stage && wcn_edma_reset(regs))
		return -EIO;
	if (readl(ram + SYNC) || readl(regs + RESET) != 1 || master_off(p) ||
	    put32(regs + RESET, 0))
		return -EIO;
	for (i = 0; i < 500; i++) {
		v = readl(ram + SYNC);
		if (v != last)
			dev_info(&p->dev, "sync[%u]=%08x\n", i, v);
		if (v == 0xf0f0f0ff)
			return master_off(p);
		if (v && v != 0xf0f0f0f0 && v != 0xf0f0f0f1 && v != 0xf0f0f0f3)
			return -EPROTO;
		last = v;
		usleep_range(5000, 5500);
	}
	return -ETIMEDOUT;
}

/* Stages 3 to 7: the whole trial runs in one work item for as long as
 * the stage lasts, so on the driver's own workqueue, never on a system
 * workqueue that another module's flush_scheduled_work() waits for.
 */
struct station_trial {
	struct workqueue_struct *wq;
	struct work_struct work;
	bool stopping;
	struct pci_dev *pdev;
	void __iomem *regs, *atu;
};

static void trial_work(struct work_struct *work)
{
	struct station_trial *t =
		container_of(work, struct station_trial, work);
	int ret = wcn_control_run(t->pdev, t->regs, t->atu, stage);

	dev_info(&t->pdev->dev, "stage %u ended: %d\n", stage, ret);
}

bool wcn_trial_stopping(struct pci_dev *p)
{
	struct station_trial *t = pci_get_drvdata(p);
	if (stage == 8)
		return wcn_shared_stopping(p, false);
	return READ_ONCE(t->stopping);
}

static void trial_stop(struct pci_dev *p)
{
	struct station_trial *t = pci_get_drvdata(p);

	if (stage == 8) {
		wcn_shared_remove(p);
		return;
	}
	if ((stage == 5 || stage == 7) && t)
		WRITE_ONCE(t->stopping, true);
	if (stage >= 3 && t)
		cancel_work_sync(&t->work);
}

static int wcn_probe(struct pci_dev *p, const struct pci_device_id *id)
{
	static const u8 expected[SHA256_DIGEST_SIZE] = {
		0xe6, 0xdf, 0xaf, 0xa7, 0x2f, 0x8b, 0x01, 0x47,
		0xb4, 0xb3, 0xfb, 0x3e, 0x7e, 0x4a, 0x27, 0x0c,
		0x60, 0x68, 0xf8, 0xa0, 0xb0, 0x26, 0x8d, 0xed,
		0x43, 0x96, 0x34, 0x71, 0x66, 0xfa, 0x18, 0x9d
	};
	static const size_t need[] = { RESET + 4, IMAGE + BYTES, 0x1031c };
	void __iomem *bars[3];
	const struct firmware *fw;
	u8 hash[SHA256_DIGEST_SIZE];
	int i, ret;

	if (stage > 8 || (stage && prepare_rings))
		return -EINVAL;
	if (!cold_load || master_off(p))
		return -ENODEV;
	ret = pcim_enable_device(p);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(bars); i++) {
		if (!i && stage && pci_resource_len(p, 0) < 0x161400)
			return -ENXIO;
		if (!(pci_resource_flags(p, 2*i) & IORESOURCE_MEM) ||
		    pci_resource_len(p, 2*i) < need[i])
			return -ENXIO;
		bars[i] = pcim_iomap_region(p, 2*i, KBUILD_MODNAME);
		if (IS_ERR(bars[i]))
			return PTR_ERR(bars[i]);
	}
	ret = request_firmware(&fw, WCN_FW, &p->dev);
	if (ret)
		return ret;
	ret = -EBADMSG;
	if (fw->size == BYTES) {
		sha256(fw->data, fw->size, hash);
		if (!memcmp(hash, expected, sizeof(hash)))
			ret = boot(p, bars[0], bars[1], bars[2], fw);
	}
	release_firmware(fw);
	if (ret)
		return dev_err_probe(&p->dev, ret, "cold boot stopped\n");
	dev_info(&p->dev, "firmware ready; DMA disabled\n");
	if (stage == 8)
		return wcn_shared_probe(p, bars[0], bars[2]);
	if (stage >= 3) {
		struct station_trial *t = devm_kzalloc(&p->dev, sizeof(*t), GFP_KERNEL);

		if (!t)
			return -ENOMEM;
		t->pdev = p;
		t->regs = bars[0];
		t->atu = bars[2];
		t->wq = devm_alloc_ordered_workqueue(&p->dev, "jingpad_wcn_stage", 0);
		if (!t->wq)
			return -ENOMEM;
		INIT_WORK(&t->work, trial_work);
		pci_set_drvdata(p, t);
		queue_work(t->wq, &t->work);
		return 0;
	}
	if (stage)
		return wcn_control_run(p, bars[0], bars[2], stage);
	if (prepare_rings)
		return wcn_edma_prepare(p);
	return 0;
}

#ifdef WCN_SLEEP
/* Sleep build (WCN_SLEEP): system sleep of the
 * stage-8 owner (shared.inc wcn_shared_suspend). sleep_d3hot=0 keeps the
 * endpoint in D0 through the sleep, to tell a D3hot failure from the rest.
 */
static bool sleep_d3hot = true;
module_param(sleep_d3hot, bool, 0644);
MODULE_PARM_DESC(sleep_d3hot, "Daily-sleep build: the endpoint in D3hot during system sleep (as the vendor)");

static int wcn_pm_suspend(struct device *dev)
{
	return stage == 8 ? wcn_shared_suspend(to_pci_dev(dev), READ_ONCE(sleep_d3hot)) : 0;
}

static int wcn_pm_resume(struct device *dev)
{
	return stage == 8 ? wcn_shared_resume(to_pci_dev(dev)) : 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(wcn_pm_ops, wcn_pm_suspend, wcn_pm_resume);
#define WCN_PM_OPS pm_sleep_ptr(&wcn_pm_ops)
#else
#define WCN_PM_OPS NULL
#endif

static const struct pci_device_id wcn_ids[] = {
	{ PCI_DEVICE(0x1db3, 0x2355) }, {}
};
MODULE_DEVICE_TABLE(pci, wcn_ids);
static struct pci_driver wcn_driver = {
	.name = "jingpad_wcn", .id_table = wcn_ids, .probe = wcn_probe,
	.remove = trial_stop, .shutdown = trial_stop,
	.driver.pm = WCN_PM_OPS,
};
module_pci_driver(wcn_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("JingPad SC2355 PCIe cold firmware loader");
MODULE_FIRMWARE(WCN_FW);
