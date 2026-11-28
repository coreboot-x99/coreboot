/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <console/console.h>
#include <device/mmio.h>
#include <device/pci_def.h>
#include <device/pci_ops.h>
#include <southbridge/intel/lynxpoint/iobp.h>
#include <southbridge/intel/lynxpoint/pch.h>
#include <types.h>

static void ehci_iobp_update(const u32 address, const u32 andvalue,
			     const u32 orvalue)
{
	const u32 before = pch_iobp_read(address);
	pch_iobp_update(address, andvalue, orvalue);
	const u32 after = pch_iobp_read(address);
	const u32 expected = (before & andvalue) | orvalue;

	printk(BIOS_DEBUG, "EHCI: IOBP %08x: %08x -> %08x\n",
	       address, before, after);
	if (after != expected)
		printk(BIOS_ERR, "EHCI: IOBP %08x expected %08x\n",
		       address, expected);
}

static void grantley_ehci_hcs_init(const pci_devfn_t dev,
				   const uintptr_t ehci_bar)
{
	const u32 old_bar = pci_read_config32(dev, PCI_BASE_ADDRESS_0);
	const u16 old_command = pci_read_config16(dev, PCI_COMMAND);

	ehci_hcs_init(dev, ehci_bar, false);

	char *const mem_bar = (char *)ehci_bar;
	printk(BIOS_DEBUG,
	       "EHCI %02x: HCSPARAMS %08x, PCI 78 %08x, 7c %08x, 8c %08x\n",
	       dev, read32(mem_bar + EHCI_HCS_PARAMS),
	       pci_read_config32(dev, 0x78), pci_read_config32(dev, 0x7c),
	       pci_read_config32(dev, 0x8c));

	pci_write_config16(dev, PCI_COMMAND, old_command);
	pci_write_config32(dev, PCI_BASE_ADDRESS_0, old_bar);
}

static void early_usb_init_common(const unsigned int first_port_block)
{
	grantley_ehci_hcs_init(PCH_EHCI1_DEV, PCH_EHCI1_TEMP_BAR0);
	grantley_ehci_hcs_init(PCH_EHCI2_DEV, PCH_EHCI2_TEMP_BAR0);

	ehci_iobp_update(0xe5007f04, 0xffffdcff, 0x00004480);

	for (unsigned int port = 0; port < physical_port_count(); port++)
		ehci_iobp_update(0xe500400f + (port + first_port_block) * 0x100,
				 ~BIT(0), 0);

	ehci_iobp_update(0xe5007f14, ~0U, BIT(20) | BIT(19));
	ehci_iobp_update(0xe5007f02, ~(BIT(23) | BIT(22)), 0);
}

void early_usb_init_wellsburg(void)
{
	/* Wellsburg stock firmware starts the per-port block at port 1. */
	early_usb_init_common(1);
}

void early_usb_init_lpt(void)
{
	/* Client Lynx Point stock firmware starts the per-port block at port 0. */
	early_usb_init_common(0);
}
