/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef NORTHBRIDGE_INTEL_GRANTLEY_PLATFORM_H
#define NORTHBRIDGE_INTEL_GRANTLEY_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>

struct grantley_board_identity {
	uint8_t board_id;
	uint32_t policy_revision;
};

enum grt_box_type {
	BOX_CBO          = 0,
	BOX_CBOBC        = 1,
	BOX_RSVD1        = 2,
	BOX_HA           = 3,
	BOX_RSVD2        = 4,
	BOX_R3QPI        = 5,
	BOX_QPIAGENT     = 6,
	BOX_R2PCIE       = 7,
	BOX_UBOX         = 8,
	BOX_IIO          = 9,
	BOX_PCU          = 10,
	BOX_MC           = 11,
	BOX_MCDDC        = 12,
	BOX_MCIO         = 13,
	BOX_IIO_PCIE_DMI = 14,
	BOX_IIO_PCIE_RP  = 15,
	BOX_IIO_PCIE_NTB = 16,
	BOX_IIO_CB       = 17,
	BOX_IIO_DFX      = 18,
	BOX_VCU          = 19,
	BOX_SBO          = 20,
	MAX_BOX_TYPES,
};

/* Return false to preserve the default PlatformInfo policy. */
bool mainboard_get_board_identity(struct grantley_board_identity *identity);

uintptr_t grt_get_cpu_pci_cfg_addr(u8 socket, u8 box_inst, u32 offset, u8 *size);

u32 grt_pci_read_ex(u8 socket, u8 box_inst, u32 offset);
void grt_pci_write_ex(u8 socket, u8 box_inst, u32 offset, u32 data);

/* PCH compatibility check for Grantley platform (Lynx Point, Wildcat Point, Wellsburg). */
bool grantley_pch_is_supported(uint16_t vendor, uint16_t device);

u32 grt_get_capid(u8 index);
u8 grt_get_num_ha(void);

void run_memory_qpi_init_peim(void);

#endif
