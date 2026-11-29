/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <acpi/acpi.h>
#include <acpi/acpigen.h>
#include <commonlib/helpers.h>
#include <cpu/cpu.h>
#include "grantley.h"

#define MWAIT_RES(state, sub_state) { \
	.addrl = (((state) << 4) | (sub_state)), \
	.space_id = ACPI_ADDRESS_SPACE_FIXED, \
	.bit_width = ACPI_FFIXEDHW_VENDOR_INTEL, \
	.bit_offset = ACPI_FFIXEDHW_CLASS_MWAIT, \
	.access_size = ACPI_FFIXEDHW_FLAG_HW_COORD, \
}

/*
 * C3 and C6 are hardware MWAIT states, not ACPI C-state types. Describe both
 * as ACPI type 2. Use the larger of the Haswell/Broadwell intel_idle exit
 * latencies; the shorter 15/41 us values hurt USB transfer throughput.
 */
static const acpi_cstate_t cstate_map[] = {
	{
		.ctype = 1,
		.latency = 1,
		.power = 0x3e8,
		.resource = MWAIT_RES(0, 0),	/* C1 */
	},
	{
		.ctype = 1,
		.latency = 10,
		.resource = MWAIT_RES(0, 1),	/* C1E */
	},
	{
		.ctype = 2,
		.latency = 40,
		.resource = MWAIT_RES(1, 0),	/* C3 */
	},
	{
		.ctype = 2,
		.latency = 133,
		.resource = MWAIT_RES(2, 0),	/* C6 */
	},
};

void grantley_generate_c_state_entries(void)
{
	acpi_cstate_t states[ARRAY_SIZE(cstate_map)] = { cstate_map[0] };
	size_t count = 1;

	/* Keep the C1 fallback even if CPUID reports no MWAIT substates. */
	for (size_t i = 1; i < ARRAY_SIZE(cstate_map); i++) {
		const uint32_t hint = cstate_map[i].resource.addrl;
		const unsigned int state = (hint >> 4) + 1;
		const unsigned int substate = hint & 0xf;

		if (cpu_get_c_substate_support(state) > substate)
			states[count++] = cstate_map[i];
	}

	acpigen_write_CST_package(states, count);
}
