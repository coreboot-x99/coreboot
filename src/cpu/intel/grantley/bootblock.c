/* SPDX-License-Identifier: GPL-2.0-only */

#include <arch/bootblock.h>
#include <arch/cpu.h>
#include <console/console.h>
#include <cpu/x86/msr.h>
#include <delay.h>
#include <device/pci_ops.h>
#include <types.h>

#include "grantley.h"
#include "grantley_routing.h"

#define DISPATCH_PIPE_CSR	0x94
#define COMMAND_PIPE_CSR	0x98
#define DATA_PIPE_CSR		0x9c

#define PIPE_DISPATCH_SYNCH_PSYSHOST	4

static void __noreturn synch_psyshost(u32 node_id)
{
	const pci_devfn_t ubox_misc = PCI_DEV(grantley_uncore_bus(), 16, 7);

	const u32 esp_val = pci_read_config32(ubox_misc, DATA_PIPE_CSR);

	pci_write_config32(ubox_misc, DISPATCH_PIPE_CSR, 0);

	do {} while (!pci_read_config32(ubox_misc, DISPATCH_PIPE_CSR));

	const u32 func_ptr = pci_read_config32(ubox_misc, DATA_PIPE_CSR);

	const u32 cfg_addr_bdf = CONFIG_ECAM_MMCONF_BASE_ADDRESS + ubox_misc;
	__asm__ volatile (
		"movl  %0, %%esp\n"	// switch to the new stack
		"pushl %3\n"		// 2nd arg (pushed first, cdecl)
		"pushl %2\n"		// 1st arg
		"call  *%1\n"		// Fn(node_id, cfg_addr_bdf)
		"ud2\n"			// trap if it ever returns
		:
		: "r"(esp_val), "r"(func_ptr), "r"(node_id), "r"(cfg_addr_bdf)
		: "memory");

	__builtin_unreachable();
}

asmlinkage void await_synch(u32 node_id);
asmlinkage void await_synch(u32 node_id)
{
	const pci_devfn_t ubox_misc = PCI_DEV(grantley_uncore_bus(), 16, 7);

	pci_write_config32(ubox_misc, DISPATCH_PIPE_CSR, 0);

	while (true) {
		const u32 dispatch = pci_read_config32(ubox_misc, DISPATCH_PIPE_CSR);

		if (dispatch == 0)
			continue;

		/* TODO: "RAS requirements" handling is missing */

		const u32 command = pci_read_config32(ubox_misc, COMMAND_PIPE_CSR);
		if (command == PIPE_DISPATCH_SYNCH_PSYSHOST) {
			synch_psyshost(node_id);
			die("Unreachable");
		}

		/* Invalid command */
		pci_write_config32(ubox_misc, DISPATCH_PIPE_CSR, 0);
	}
}
