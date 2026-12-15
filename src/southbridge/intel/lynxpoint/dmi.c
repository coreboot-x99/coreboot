/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <console/console.h>
#include <southbridge/intel/lynxpoint/pch.h>
#include <types.h>

/* DMI link capability register in the PCH RCBA. */
#define DMI_LCAP		0x21a4
#define DMI_LCAP_MLS		0x0f
#define DMI_LCAP_GEN2		0x02

/*
 * DMI link control 2. Reverse-engineered firmware behavior: the 4-bit
 * target link speed field is at RCBA 0x21b0 on both Wellsburg and
 * Lynx Point.
 */
#define DMI_DLCTL2_MLS		0x0f
#define DMI_DLCTL2_GEN1		0x01
#define DMI_DLCTL2_GEN2		0x02

static void pch_dmi_force_gen1(void)
{
	/*
	 * Leave a non-Gen2 target in the register so callers that verify the
	 * PCH side before training the CPU end do not proceed on a stale value.
	 */
	RCBA8_AND_OR(DLCTL2, ~DMI_DLCTL2_MLS, DMI_DLCTL2_GEN1);
}

void pch_dmi_setup_physical_layer(void)
{
	const u32 lcap = RCBA32(DMI_LCAP);

	if ((lcap & DMI_LCAP_MLS) != DMI_LCAP_GEN2) {
		printk(BIOS_WARNING, "DMI: PCH link capability 0x%08x lacks Gen2\n", lcap);
		pch_dmi_force_gen1();
		return;
	}

	/* Set Gen 2 Common Clock N_FTS */
	RCBA32_AND_OR(0x2340, ~0x00ff0000, 0x3a << 16);

	/* Set Target Link Speed to DMI Gen2 and verify the PCH accepted it. */
	RCBA8_AND_OR(DLCTL2, ~DMI_DLCTL2_MLS, DMI_DLCTL2_GEN2);
	const u8 target = RCBA8(DLCTL2) & DMI_DLCTL2_MLS;
	if (target != DMI_DLCTL2_GEN2) {
		printk(BIOS_ERR, "DMI: PCH did not accept Gen2 target (DLCTL2 0x%02x)\n",
		       RCBA8(DLCTL2));
		pch_dmi_force_gen1();
	}
}

#define VC_ACTIVE	(1U << 31)

#define VCNEGPND	(1 << 1)

void pch_dmi_tc_vc_mapping(const u32 vc0, const u32 vc1, const u32 vcp, const u32 vcm)
{
	printk(BIOS_DEBUG, "Programming PCH DMI VC/TC mappings...\n");

	RCBA32_AND_OR(CIR0050, ~(0xf << 20), 2 << 20);
	if (vcp & VC_ACTIVE)
		RCBA32_OR(CIR0050, 1 << 19 | 1 << 17);

	RCBA32(CIR0050);	/* Ensure posted write hits */

	/* Use the same virtual channel mapping on both ends of the DMI link */
	RCBA32(V0CTL) = vc0;
	RCBA32(V1CTL) = vc1;
	RCBA32(V1CTL);		/* Ensure posted write hits */
	RCBA32(VPCTL) = vcp;
	RCBA32(VPCTL);		/* Ensure posted write hits */
	RCBA32(VMCTL) = vcm;

	/* Lock the registers */
	RCBA32_OR(CIR0050, 1U << 31);
	RCBA32(CIR0050);	/* Ensure posted write hits */

	printk(BIOS_DEBUG, "Waiting for PCH DMI VC negotiation... ");
	do {} while (RCBA16(V0STS) & VCNEGPND);
	do {} while (RCBA16(V1STS) & VCNEGPND);
	do {} while (RCBA16(VPSTS) & VCNEGPND);
	do {} while (RCBA16(VMSTS) & VCNEGPND);
	printk(BIOS_DEBUG, "done!\n");
}
