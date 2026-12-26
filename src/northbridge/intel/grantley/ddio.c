/* SPDX-License-Identifier: GPL-2.0-only */

#include <arch/io.h>
#include <console/console.h>
#include <cpu/intel/grantley/grantley_routing.h>
#include <device/pci.h>
#include <device/pci_def.h>
#include <device/pci_ids.h>
#include <device/pci_ops.h>
#include <southbridge/intel/lynxpoint/pch.h>
#include "ddio.h"
#include "platform.h"

#define IIO_CORE_DEV			PCI_DEV(0, 5, 0)
#define IIO_CORE_ID_HSX			0x2f28
#define IIO_CORE_ID_BDX			0x6f28

#define IIO_CPUBUSNO			0x108
#define IIO_MISCCTRL			0x1c0
#define IIO_MISCCTRL_DDIO_OFF		BIT(24)

#define IIO_BUS_RULE_MASK		0x1ffff

static u32 grantley_read_miscctrl(u32 signature)
{
	u16 host;
	u16 device;
	u32 bus_rule;
	u32 value;

	switch (signature) {
	case 0x306f2:
		host = 0x2f00;
		device = IIO_CORE_ID_HSX;
		break;
	case 0x406f1:
		host = 0x6f00;
		device = IIO_CORE_ID_BDX;
		break;
	default:
		return 0;
	}

	if (pci_s_read_config32(PCI_DEV(0, 0, 0), PCI_VENDOR_ID) !=
	    PCI_ID(PCI_VID_INTEL, host) ||
	    pci_s_read_config32(IIO_CORE_DEV, PCI_VENDOR_ID) !=
	    PCI_ID(PCI_VID_INTEL, device))
		return 0;

	bus_rule = pci_s_read_config32(IIO_CORE_DEV, IIO_CPUBUSNO) &
		   IIO_BUS_RULE_MASK;
	if (bus_rule != GRANTLEY_COLD_IIO_BUS_RULE &&
	    bus_rule != GRANTLEY_WARM_IIO_BUS_RULE)
		return 0;

	value = pci_s_read_config32(IIO_CORE_DEV, IIO_MISCCTRL);
	return value == UINT32_MAX ? 0 : value;
}

/* Check every bus 0 function, including the sparse slots PCH setup can hide. */
static bool pci_bus_is_idle(u32 lpc_id)
{
	for (unsigned int slot = 0; slot < 32; slot++) {
		for (unsigned int fn = 0; fn < 8; fn++) {
			const pci_devfn_t dev = PCI_DEV(0, slot, fn);
			const u32 id = pci_s_read_config32(dev, PCI_VENDOR_ID);
			u16 command;
			u8 header;

			if (id == UINT32_MAX && dev != PCH_LPC_DEV)
				continue;

			command = pci_s_read_config16(dev, PCI_COMMAND);
			header = pci_s_read_config8(dev, PCI_HEADER_TYPE);

			if (dev == PCH_LPC_DEV) {
				/*
				 * The LPC bridge has a hardwired multi-function
				 * header and reports the first three command
				 * bits as ones. ISA DMA is checked separately.
				 */
				if (id != lpc_id || header != BIT(7) ||
				    command != (PCI_COMMAND_IO |
						PCI_COMMAND_MEMORY |
						PCI_COMMAND_MASTER))
					return false;
				continue;
			}

			/* Before memory init, absent functions can read all zero. */
			if (!id && !command && !header)
				continue;

			if (!(u16)id || (u16)id == UINT16_MAX ||
			    (command & PCI_COMMAND_MASTER) ||
			    (header & 0x7f) > PCI_HEADER_TYPE_CARDBUS)
				return false;
		}
	}

	return true;
}

static bool pch_dma_path_is_idle(void)
{
	if (pci_s_read_config32(PCH_LPC_DEV, PMBASE) != (DEFAULT_PMBASE | 1) ||
	    pci_s_read_config8(PCH_LPC_DEV, ACPI_CNTL) != ACPI_EN)
		return false;

	/* Both DMA controllers must have every channel masked. */
	if (inb(0x0f) != 0x0f || inb(0xde) != 0x0f)
		return false;

	/* Reject pending requests and terminal counts. Reads consume TC bits. */
	if (inb(0x08) || inb(0xd0))
		return false;

	return !(inw(DEFAULT_PMBASE + PM1_STS) & BM_STS);
}

u32 grantley_ddio_probe(u32 signature, u32 lpc)
{
	if (!grantley_pch_is_supported(lpc & 0xffff, lpc >> 16))
		return 0;

	const u32 first = grantley_read_miscctrl(signature);
	if (!first || !pci_bus_is_idle(lpc))
		return 0;

	/*
	 * The bus walk can overlap a policy change. Reject a moved register
	 * so configure never acts on a snapshot from before the walk.
	 */
	return grantley_read_miscctrl(signature) == first ? first : 0;
}

/*
 * Change only the DDIO bit, and only while all bus 0 functions and the ISA
 * DMA/PM path are quiescent. This is a pre-DMA policy decision, not a
 * quiesce mechanism: never retry after USB or the PEIM has enabled DMA.
 * The low byte holds a write-once PHY field, so write the high byte alone.
 */
void grantley_ddio_configure(u32 signature, u32 lpc, u32 initial)
{
	u32 target;
	u32 readback;

	if (CONFIG(USBDEBUG_IN_PRE_RAM) || !initial ||
	    initial != grantley_ddio_probe(signature, lpc)) {
		printk(BIOS_WARNING,
		       "IIO: DDIO unchanged, bus state is not safe\n");
		return;
	}

	if (CONFIG(GRANTLEY_DDIO))
		target = initial & ~IIO_MISCCTRL_DDIO_OFF;
	else
		target = initial | IIO_MISCCTRL_DDIO_OFF;

	if (target == initial)
		return;

	if (!pch_dma_path_is_idle()) {
		printk(BIOS_WARNING,
		       "IIO: DDIO unchanged, LPC or DMA is active\n");
		return;
	}

	pci_s_write_config8(IIO_CORE_DEV, IIO_MISCCTRL + 3, target >> 24);
	readback = pci_s_read_config32(IIO_CORE_DEV, IIO_MISCCTRL);
	if (readback != target)
		printk(BIOS_ERR,
		       "IIO: DDIO readback %08x does not match %08x\n",
		       readback, target);
}

void grantley_ddio_report(u32 signature)
{
	const u32 value = grantley_read_miscctrl(signature);
	bool enabled;

	if (!value) {
		printk(BIOS_WARNING, "IIO: DDIO state unavailable\n");
		return;
	}

	enabled = !(value & IIO_MISCCTRL_DDIO_OFF);
	printk(enabled == CONFIG(GRANTLEY_DDIO) ? BIOS_INFO : BIOS_WARNING,
	       "IIO: DDIO %s after memory init (IIOMISCCTRL=%08x)\n",
	       enabled ? "enabled" : "disabled", value);
}
