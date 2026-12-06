/* SPDX-License-Identifier: GPL-2.0-only */

#include <arch/romstage.h>
#include <arch/symbols.h>
#include <cbmem.h>
#include <cbfs.h>
#include <console/console.h>
#include <cpu/cpu.h>
#include <cpu/x86/msr.h>
#include <cpu/intel/grantley/grantley.h>
#include <cpu/intel/grantley/grantley_routing.h>
#include <device/pci_def.h>
#include <device/pci_ops.h>
#include <post.h>
#include <romstage_common.h>
#include <romstage_handoff.h>
#include <southbridge/intel/lynxpoint/pch.h>
#include <static.h>

#include "chip.h"
#include "iio.h"
#include "platform.h"
#include "memmap.h"

bool __weak mainboard_get_board_identity(struct grantley_board_identity *identity)
{
	return false;
}

void mainboard_romstage_entry(void)
{
	uint32_t host = pci_s_read_config32(PCI_DEV(0, 0, 0), PCI_VENDOR_ID);
	uint32_t pch = pci_s_read_config32(PCI_DEV(0, 0x1f, 0), PCI_VENDOR_ID);

	/* Initialize PCH BARs, GPIOs and un-halt timers */
	early_pch_init();

	report_cpu_info();

	printk(BIOS_INFO, "Grantley diagnostic: host %08x, LPC %08x\n", host, pch);
	printk(BIOS_INFO, "Found %u HAs\n", grt_get_num_ha());

	if (!grantley_pch_is_supported(pch & 0xffff, pch >> 16))
		printk(BIOS_WARNING, "Grantley: unrecognized PCH %04x:%04x, "
		       "continuing with unvalidated early setup\n",
		       pch & 0xffff, pch >> 16);

	/* Load the external UncoreInitPeim memory initializer. */
	if (CONFIG(HAVE_INTEL_UNCORE_BIN)) {
		run_memory_qpi_init_peim();
	} else {
		post_code(0xe3);
		die("Grantley: native memory/QPI init not implemented\n");
	}

	romstage_handoff_init(false);

	post_code(0x37);
	printk(BIOS_INFO, "Grantley: memory initialization complete\n");

	/* Let the links train while the later stages load. */
	grantley_iio_init(config_of_soc());
}
