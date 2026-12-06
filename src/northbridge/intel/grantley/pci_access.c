/* SPDX-License-Identifier: GPL-2.0-only */

#include <assert.h>
#include <console/console.h>
#include <cpu/cpu.h>
#include <cpu/x86/msr.h>
#include <cpu/intel/grantley/grantley.h>
#include <cpu/intel/grantley/grantley_routing.h>
#include <device/pci_def.h>
#include <device/pci_ops.h>
#include <types.h>

#include "memmap.h"
#include "platform.h"

enum {
	MC_MAIN          = 0,
	MC_MAINEXT       = 1,
	MAX_MC_FUNC_BLKS = 2,
};

enum {
	MCDDC_CTL           = 0,
	MCDDC_DP            = 1,
	MCDDC_DESC          = 2,
	MAX_MCDDC_FUNC_BLKS = 4,
};

enum {
	MCIO_DDRIOGBC      = 0,
	MCIO_DDRIOEXTGBC   = 1,
	MCIO_DDRIO         = 2,
	MCIO_DDRIOEXT      = 3,
	MCIO_DDRIOMCC      = 4,
	MCIO_DDRIOEXTMCC   = 5,
	MAX_MCIO_FUNC_BLKS = 6,
};

enum {
	MAX_INST_IN_MC    = 4,
	MAX_INST_IN_MCDDC = 4, // Changed to simplify CSR lookup tables
	MAX_INST_IN_MCIO  = 4,
};

static u32 grt_get_bus_number(u8 socket, u8 box_type)
{
	/* TODO: Handle multiple sockets */
	switch (box_type) {
	case BOX_IIO:
	case BOX_IIO_PCIE_DMI:
	case BOX_IIO_PCIE_NTB:
	case BOX_IIO_PCIE_RP:
	case BOX_IIO_DFX:
	case BOX_IIO_CB:
		return grantley_iio_bus();
	default:
		return grantley_uncore_bus();
	}
}

static u32 grt_get_device_number(u8 box_type, u8 box_inst, u8 func_blk)
{
	const bool is_1ha = grt_get_num_ha() == 1;

	switch (box_type) {
	case BOX_CBO:
		return 12 + (box_inst / 8);
	case BOX_HA:
		return 18;
	case BOX_R3QPI:
		return 11;
	case BOX_QPIAGENT:
		return 8 + box_inst;
	case BOX_CBOBC:
		return 15;
	case BOX_R2PCIE:
		return 16;
	case BOX_UBOX:
		return 16;
	case BOX_IIO:
		return 5;
	case BOX_IIO_DFX:
		return 6 + (box_inst / 8);
	case BOX_IIO_PCIE_DMI:
		return 0;
	case BOX_PCU:
		return 30;
	case BOX_MC:
		if (is_1ha)
			return 19;
		else
			return 19 + 3 * box_inst;
	case BOX_MCDDC:
		switch (func_blk) {
		case MCDDC_CTL:
		case MCDDC_DP:
			if (is_1ha)
				return 20 + 1 * (box_inst / 2);
			else
				return 20 + 3 * (box_inst / 2);

		case MCDDC_DESC:
			if (is_1ha)
				return 19;
			else
				return 19 + 3 * (box_inst / 2);
		default:
			die("\nInvalid func_blk %u for BOX_MCDDC\n", func_blk);
		}
	case BOX_MCIO:
		switch (func_blk) {
		case MCIO_DDRIOGBC:
		case MCIO_DDRIOEXTGBC:
			return 19;
		case MCIO_DDRIO:
		case MCIO_DDRIOEXT:
		case MCIO_DDRIOMCC:
		case MCIO_DDRIOEXTMCC:
			return box_inst < 2 ? 20 : 23;
		default:
			die("\nInvalid func_blk %u for BOX_MCIO\n", func_blk);
		}
	case BOX_VCU:
		return 31;
	case BOX_SBO:
		return 15;
	default:
		die("\nInvalid box type %u\n", box_type);
	}
}

static u32 grt_get_function_number_inner(u8 box_type, u8 box_inst, u8 func_blk)
{
	/* Only captures information for the first instance of a box */
	static const u8 first_func_table[MAX_BOX_TYPES][8] = {
		[BOX_CBO]          = {   0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
		[BOX_CBOBC]        = {   4,    5,    6, 0xff, 0xff, 0xff, 0xff, 0xff},
		[BOX_RSVD1]        = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
		[BOX_HA]           = {   0,    1,    2,    3, 0xff, 0xff, 0xff, 0xff},
		[BOX_RSVD2]        = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
		[BOX_R3QPI]        = {   0,    1,    2, 0xff, 0xff, 0xff, 0xff, 0xff},
		[BOX_QPIAGENT]     = {   0,    2,    3,    4,    5,    6,    7, 0xff},
		[BOX_R2PCIE]       = {   0,    1, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
		[BOX_UBOX]         = {   5,    6,    7, 0xff, 0xff, 0xff, 0xff, 0xff},
		[BOX_IIO]          = {   0,    1,    2, 0xff,    4, 0xff,    6,    0},
		[BOX_PCU]          = {   0,    1,    2,    3,    4,    5,    6,    7},
		[BOX_MC]           = {   0,    1, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
		[BOX_MCDDC]        = {   0,    1,    0,    1, 0xff, 0xff, 0xff, 0xff},
		[BOX_MCIO]         = {   4,    5,    4,    5,    6,    7, 0xff, 0xff},
		[BOX_IIO_PCIE_DMI] = {   0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
		[BOX_IIO_PCIE_RP]  = {   0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
		[BOX_IIO_PCIE_NTB] = {   0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
		[BOX_IIO_CB]       = {   0,    1,    2,    3,    4,    5,    6,    7},
		[BOX_IIO_DFX]      = {   0,    1,    2, 0xff, 0xff, 0xff, 0xff, 0xff},
		[BOX_VCU]          = {   0, 0xff,    2, 0xff, 0xff, 0xff, 0xff, 0xff},
		[BOX_SBO]          = {   0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
	};
	static const u8 mc_func_table[2][MAX_MCDDC_FUNC_BLKS][MAX_INST_IN_MC] = {
		{	/* HSX/BDX 1HA */
			[MC_MAIN]    = {   0, 0xff, 0xff, 0xff},
			[MC_MAINEXT] = {   1, 0xff, 0xff, 0xff},
		}, {	/* HSX/BDX 2HA */
			[MC_MAIN]    = {   0,    0, 0xff, 0xff},
			[MC_MAINEXT] = {   1,    1, 0xff, 0xff},
		},
	};
	static const u8 mcddc_func_table[2][MAX_MCDDC_FUNC_BLKS][MAX_INST_IN_MCDDC] = {
		{	/* HSX/BDX 1HA */
			[MCDDC_CTL]  = {   0,    1,    0,    1},
			[MCDDC_DP]   = {   2,    3,    2,    3},
			[MCDDC_DESC] = {   2,    3,    4,    5},
		}, {	/* HSX/BDX 2HA */
			[MCDDC_CTL]  = {   0,    1,    0,    1},
			[MCDDC_DP]   = {   2,    3,    2,    3},
			[MCDDC_DESC] = {   2,    3,    2,    3},
		},
	};
	static const u8 mcio_func_table[2][MAX_MCIO_FUNC_BLKS][MAX_INST_IN_MCIO] = {
		{	/* HSX/BDX 1HA */
			[MCIO_DDRIOGBC]    = {   6, 0xff, 0xff, 0xff},
			[MCIO_DDRIOEXTGBC] = {   7, 0xff, 0xff, 0xff},
			[MCIO_DDRIO]       = {   4,    6,    4,    6},
			[MCIO_DDRIOEXT]    = {   5,    7,    5,    7},
			[MCIO_DDRIOMCC]    = {   6,    6,    6,    6},
			[MCIO_DDRIOEXTMCC] = {   7,    7,    7,    7},
		}, {	/* HSX/BDX 2HA */
			[MCIO_DDRIOGBC]    = {0xff, 0xff, 0xff, 0xff},
			[MCIO_DDRIOEXTGBC] = {0xff, 0xff, 0xff, 0xff},
			[MCIO_DDRIO]       = {   4,    6,    4,    6},
			[MCIO_DDRIOEXT]    = {   5,    7,    5,    7},
			[MCIO_DDRIOMCC]    = {   6,    6,    6,    6},
			[MCIO_DDRIOEXTMCC] = {   7,    7,    7,    7},
		},
	};

	const bool is_2ha = grt_get_num_ha() == 2;
	const u8 first_func = first_func_table[box_type][func_blk];

	switch (box_type) {
	case BOX_CBO:
		return box_inst % 8;
	case BOX_HA:
		if (box_inst < 2)
			return first_func + (4 * box_inst);
		else
			return 0xff;
	case BOX_QPIAGENT: {
		/* QPIAGENT instance 1 lacks function 7 */
		if (box_inst >= 3 || (box_inst == 1 && first_func == 7))
			return 0xff;
		else
			return first_func;
	}
	/* Single-instance boxes */
	case BOX_CBOBC:
	case BOX_R2PCIE:
	case BOX_UBOX:
	case BOX_IIO:
	case BOX_IIO_PCIE_RP:
	case BOX_IIO_PCIE_DMI:
	case BOX_IIO_PCIE_NTB:
	case BOX_VCU:
	case BOX_PCU:
		return first_func;
	case BOX_IIO_DFX:
		if (box_inst < 11 && first_func != 0xff)
			return box_inst % 8;
		else
			return 0xff;
	case BOX_R3QPI:
		if (box_inst < 2)
			return first_func + 4 * box_inst;
		else
			return 0xff;
	case BOX_MC:
		if (box_inst < MAX_INST_IN_MC)
			return mc_func_table[is_2ha][func_blk][box_inst];
		else
			return 0xff;
	case BOX_MCDDC:
		if (box_inst < MAX_INST_IN_MCDDC)
			return mcddc_func_table[is_2ha][func_blk][box_inst];
		else
			return 0xff;
	case BOX_MCIO:
		if (box_inst < MAX_INST_IN_MCIO)
			return mcio_func_table[is_2ha][func_blk][box_inst];
		else
			return 0xff;
	case BOX_SBO:
		if (box_inst < 4)
			return first_func + box_inst;
		else
			return 0xff;
	default:
		die("\nInvalid box type %u\n", box_type);
	}
}

static u32 grt_get_function_number(u8 box_type, u8 box_inst, u8 func_blk)
{
	const u32 func = grt_get_function_number_inner(box_type, box_inst, func_blk);
	if (func > 7) {
		die("\nBad func_blk %u accessed for num_ha: %u, box_type: %d, box_inst: %d\n",
		    func_blk, grt_get_num_ha(), box_type, box_inst);
	}
	return func;
}

union csr_offset {
	struct __packed {
		u32 offset   : 12;
		u32 size     :  3;
		u32 pseudo   :  1;
		u32 func_blk :  8;
		u32 box_type :  8;
	};
	u32 raw;
};

uintptr_t grt_get_cpu_pci_cfg_addr(u8 socket, u8 box_inst, u32 offset, u8 *size)
{
	union csr_offset reg_offset = { .raw = offset };

	const u8 box_type = reg_offset.box_type;
	const u8 func_blk = reg_offset.func_blk;

	if (reg_offset.pseudo) {
		die("\nUnsupported pseudo for offset: 0x%08x\n", offset);
	}
	if (size)
		*size = reg_offset.size;

	const u32 bus = grt_get_bus_number(socket, box_type);
	const u32 dev = grt_get_device_number(box_type, box_inst, func_blk);
	const u32 fun = grt_get_function_number(box_type, box_inst, func_blk);

	return CONFIG_ECAM_MMCONF_BASE_ADDRESS + PCI_DEV(bus, dev, fun) + reg_offset.offset;
}

u32 grt_pci_read_ex(u8 socket, u8 box_inst, u32 offset)
{
	u8 size = 0;
	const uintptr_t addr = grt_get_cpu_pci_cfg_addr(socket, box_inst, offset, &size);

	switch (size) {
	case sizeof(u8):
		return read8p(addr);
	case sizeof(u16):
		return read16p(addr);
	case sizeof(u32):
		return read32p(addr);
	default:
		die("\n%s: Invalid register size for offset: 0x%08x\n", __func__, offset);
	}
}

void grt_pci_write_ex(u8 socket, u8 box_inst, u32 offset, u32 data)
{
	u8 size = 0;
	const uintptr_t addr = grt_get_cpu_pci_cfg_addr(socket, box_inst, offset, &size);

	switch (size) {
	case sizeof(u8):
		write8p(addr, data);
		break;
	case sizeof(u16):
		write16p(addr, data);
		break;
	case sizeof(u32):
		write32p(addr, data);
		break;
	default:
		die("\n%s: Invalid register size for offset: 0x%08x\n", __func__, offset);
	}
}
