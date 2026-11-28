/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <device/mmio.h>
#include <device/pci_def.h>
#include <device/pci_ops.h>
#include <southbridge/intel/lynxpoint/iobp.h>
#include <southbridge/intel/lynxpoint/pch.h>
#include <types.h>

unsigned int is_usbr_enabled(void)
{
	return !!(pci_read_config32(PCH_XHCI_DEV, XHCI_USB3FUS) & BIT(5));
}

static void ehci_hcs_init(const pci_devfn_t dev, const uintptr_t ehci_bar)
{
	pci_write_config32(dev, PCI_BASE_ADDRESS_0, ehci_bar);

	/** FIXME: Determine whether Bus Master is required (or clean it up afterwards) **/
	pci_or_config16(dev, PCI_COMMAND, PCI_COMMAND_MASTER | PCI_COMMAND_MEMORY);

	char *const mem_bar = (char *)ehci_bar;

	/**
	 * Shared EHCI/XHCI ports w/a.
	 * This step is required when some of the ports are routed to EHCI
	 * and other ports are routed XHCI at the same time.
	 *
	 * FIXME: Under which conditions should this be done?
	 */
	pci_and_config16(dev, 0x78, ~0x03);

	/* Skip reset if usbdebug is enabled */
	if (!CONFIG(USBDEBUG_IN_PRE_RAM))
		setbits32(mem_bar + EHCI_USB_CMD, EHCI_USB_CMD_HCRESET);

	/* 2: Configure number of controllers and ports */
	pci_or_config16(dev, EHCI_ACCESS_CNTL, ACCESS_CNTL_ENABLE);
	clrsetbits32(mem_bar + EHCI_HCS_PARAMS, 0xf << 12, 0);
	clrsetbits32(mem_bar + EHCI_HCS_PARAMS, 0xf <<  0, 2 + is_usbr_enabled());
	pci_and_config16(dev, EHCI_ACCESS_CNTL, ~ACCESS_CNTL_ENABLE);

	pci_or_config16(dev, 0x78, BIT(2));
	pci_or_config16(dev, 0x7c, BIT(14) | BIT(7));
	pci_update_config32(dev, 0x8c, ~(0xf << 8), (4 << 8));
	pci_update_config32(dev, 0x8c, ~BIT(26), BIT(17));
}

unsigned int physical_port_count(void)
{
	return MAX_USB2_PORTS;
}

void common_ehci_hcs_init(void)
{
	const bool is_lp = CONFIG(INTEL_LYNXPOINT_LP);

	ehci_hcs_init(PCH_EHCI1_DEV, PCH_EHCI1_TEMP_BAR0);
	if (!is_lp)
		ehci_hcs_init(PCH_EHCI2_DEV, PCH_EHCI2_TEMP_BAR0);

	pch_iobp_update(0xe5007f04, 0, 0x00004481);

	for (unsigned int port = 0; port < physical_port_count(); port++)
		pch_iobp_update(0xe500400f + port * 0x100, ~(1 << 0), 0 << 0);

	pch_iobp_update(0xe5007f14, ~(3 << 19), (3 << 19));

	if (is_lp)
		pch_iobp_update(0xe5007f02, ~(3 << 22), (0 << 22));
}
