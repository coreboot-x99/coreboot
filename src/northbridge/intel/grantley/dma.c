/* SPDX-License-Identifier: GPL-2.0-only */

#include <arch/mmio.h>
#include <console/console.h>
#include <device/device.h>
#include <device/pci.h>
#include <device/pci_ids.h>
#include <device/pci_ops.h>
#include <device/resource.h>
#include <types.h>

#define DMA_DCAOFFSET		0x14	/* word: offset of the DCA block in the channel window */
#define DMA_DCA_VERSION		0x00
#define DMA_DCA_VERSION_MAJOR	0xf0
#define DMA_DCA_VERSION_1	0x10
#define DMA_DCA_TAG_MAP_LOW	0x10
#define DMA_DCA_TAG_MAP_HIGH	0x14
/*
 * Stock firmware map. Tags 0 to 2 invert APIC ID bits 5 to 7, tags 3 and 4
 * are literal ones, and tags 5 to 7 are hardwired to zero. This keeps the
 * tag non-zero for every 8-bit APIC ID.
 */
#define DMA_DCA_TAG_MAP_LOW_VALUE	0x01878685
#define DMA_DCA_TAG_MAP_HIGH_VALUE	0x00000001
#define DMA_DCA_TAG_MAP_HIGH_MASK	0x000000ff

static void dma_program_dca_tag_map(struct device *dev)
{
	struct resource *res;
	u16 dca_offset;
	u8 version;
	u32 low, high;
	void *bar;

	res = probe_resource(dev, PCI_BASE_ADDRESS_0);
	if (!res || !res->base || res->size < DMA_DCA_TAG_MAP_HIGH + sizeof(u32))
		return;

	bar = (void *)(uintptr_t)res->base;
	dca_offset = read16(bar + DMA_DCAOFFSET);
	if (!dca_offset || dca_offset > res->size - (DMA_DCA_TAG_MAP_HIGH + sizeof(u32))) {
		printk(BIOS_WARNING, "%s: invalid DCA block offset %04x\n", dev_path(dev), dca_offset);
		return;
	}

	/* The DCA block version is independent of the IOAT engine version. */
	version = read8(bar + dca_offset + DMA_DCA_VERSION);
	if ((version & DMA_DCA_VERSION_MAJOR) != DMA_DCA_VERSION_1) {
		printk(BIOS_WARNING, "%s: unsupported DCA version %02x\n", dev_path(dev), version);
		return;
	}

	write32(bar + dca_offset + DMA_DCA_TAG_MAP_LOW, DMA_DCA_TAG_MAP_LOW_VALUE);
	write32(bar + dca_offset + DMA_DCA_TAG_MAP_HIGH, DMA_DCA_TAG_MAP_HIGH_VALUE);

	low = read32(bar + dca_offset + DMA_DCA_TAG_MAP_LOW);
	high = read32(bar + dca_offset + DMA_DCA_TAG_MAP_HIGH);
	if (low != DMA_DCA_TAG_MAP_LOW_VALUE ||
	    (high & DMA_DCA_TAG_MAP_HIGH_MASK) != DMA_DCA_TAG_MAP_HIGH_VALUE)
		printk(BIOS_WARNING,
		       "%s: DCA tag map readback %08x/%08x, expected %08x/%08x\n",
		       dev_path(dev), low, high, DMA_DCA_TAG_MAP_LOW_VALUE,
		       DMA_DCA_TAG_MAP_HIGH_VALUE);
}

/*
 * Runs from dev_initialize(), i.e. after the channel window has been assigned
 * and its memory decode enabled; the .enable hook is not used because it also
 * runs while the bus is still being probed.
 */
static void dma_init(struct device *dev)
{
	if (!dev->enabled)
		return;

	dma_program_dca_tag_map(dev);
}

static struct device_operations dma_ops = {
	.read_resources		= pci_dev_read_resources,
	.set_resources		= pci_dev_set_resources,
	.enable_resources	= pci_dev_enable_resources,
	.init			= dma_init,
	.ops_pci		= &pci_dev_ops_pci,
};

static const unsigned short pci_device_ids[] = {
	0x2f20, /* Xeon E5 v3 DMA channel 0 */
	0x2f21, /* Xeon E5 v3 DMA channel 1 */
	0x2f22, /* Xeon E5 v3 DMA channel 2 */
	0x2f23, /* Xeon E5 v3 DMA channel 3 */
	0x2f24, /* Xeon E5 v3 DMA channel 4 */
	0x2f25, /* Xeon E5 v3 DMA channel 5 */
	0x2f26, /* Xeon E5 v3 DMA channel 6 */
	0x2f27, /* Xeon E5 v3 DMA channel 7 */
	0x6f20, /* Xeon E5 v4 DMA channel 0 */
	0x6f21, /* Xeon E5 v4 DMA channel 1 */
	0x6f22, /* Xeon E5 v4 DMA channel 2 */
	0x6f23, /* Xeon E5 v4 DMA channel 3 */
	0x6f24, /* Xeon E5 v4 DMA channel 4 */
	0x6f25, /* Xeon E5 v4 DMA channel 5 */
	0x6f26, /* Xeon E5 v4 DMA channel 6 */
	0x6f27, /* Xeon E5 v4 DMA channel 7 */
	0
};

static const struct pci_driver grantley_dma __pci_driver = {
	.ops		= &dma_ops,
	.vendor		= PCI_VID_INTEL,
	.devices	= pci_device_ids,
};
