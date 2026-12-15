/* SPDX-License-Identifier: GPL-2.0-only */

#include <arch/io.h>
#include <console/console.h>
#include <device/mmio.h>
#include <device/pci_ops.h>
#include <device/pci_def.h>
#include <device/pci_ids.h>
#include <northbridge/intel/grantley/platform.h>
#include <pc80/mc146818rtc.h>
#include <timer.h>
#include <types.h>

#include "pch.h"
#include "hsio/hsio.h"

#define GCS_ALTERNATE_ACCESS BIT(4)

/* CPU side of the DMI link (bus 0, device 0, function 0). */
#define DMI_LNKCAP		0x9c
#define DMI_LNKCON		0x1b0
#define DMI_LNKSTS		0x1b2
#define DMI_LNKCON2		0x1c0
#define DMI_MISCCTRLSTS_0	0x188
#define DMI_DISABLE_L0S_TX	BIT(31)

/* PCH side of the DMI link, reverse-engineered RCBA offsets for Wellsburg. */
#define DMI_LCAP		0x21a4
#define DMI_LCAP_MLS		0x0f
#define DMI_LCAP_GEN2		0x02
#define DMI_DLCTL2_MLS		0x0f
#define DMI_DLCTL2_GEN1		0x01
#define DMI_DLCTL2_GEN2		0x02

#define PCH_MSUNIT_DID		0x8d7c

static void dmi_print_link_status(int loglevel)
{
	const u16 lnksts = pci_s_read_config16(PCI_DEV(0, 0, 0), DMI_LNKSTS);
	printk(loglevel, "DMI: Running at Gen%u x%u\n",
	       lnksts & 0xf, (lnksts >> 4) & 0x1f);
}

static void dmi_retrain(void)
{
	const pci_devfn_t dmi = PCI_DEV(0, 0, 0);

	pci_s_write_config16(dmi, DMI_LNKCON,
			     pci_s_read_config16(dmi, DMI_LNKCON) | PCI_EXP_LNKCTL_RL);
	if (!wait_ms(100, !(pci_s_read_config16(dmi, DMI_LNKSTS) & PCI_EXP_LNKSTA_LT)))
		printk(BIOS_ERR, "DMI: Link training timed out\n");
}

static bool pch_dmi_set_gen2_target(void)
{
	const u32 lcap = RCBA32(DMI_LCAP);

	if ((lcap & DMI_LCAP_MLS) != DMI_LCAP_GEN2) {
		printk(BIOS_WARNING, "DMI: PCH link capability 0x%08x lacks Gen2\n", lcap);
		RCBA8_AND_OR(DLCTL2, ~DMI_DLCTL2_MLS, DMI_DLCTL2_GEN1);
		return false;
	}

	/* Set Gen 2 Common Clock N_FTS */
	RCBA32_AND_OR(0x2340, ~0x00ff0000, 0x3a << 16);

	/* Set Target Link Speed to DMI Gen2 and verify the PCH accepted it. */
	RCBA8_AND_OR(DLCTL2, ~DMI_DLCTL2_MLS, DMI_DLCTL2_GEN2);
	if ((RCBA8(DLCTL2) & DMI_DLCTL2_MLS) != DMI_DLCTL2_GEN2) {
		printk(BIOS_ERR, "DMI: PCH did not accept Gen2 target (DLCTL2 0x%02x)\n",
		       RCBA8(DLCTL2));
		RCBA8_AND_OR(DLCTL2, ~DMI_DLCTL2_MLS, DMI_DLCTL2_GEN1);
		return false;
	}

	return true;
}

void early_pch_init_dmi_gen2(void);

/*
 * Train the DMI link before memory initialization, as Haswell does in
 * early_dmi and as the order observed in the stock firmware intends. The PCH
 * target speed is verified before programming the CPU end. Called from
 * early_pch_init() after the PCH DMI misc registers are programmed.
 */
void early_pch_init_dmi_gen2(void)
{
	const pci_devfn_t dmi = PCI_DEV(0, 0, 0);

	if (!pch_dmi_set_gen2_target())
		return;

	/* The DMI transmitter does not support L0s; set before retraining. */
	pci_or_config32(dmi, DMI_MISCCTRLSTS_0, DMI_DISABLE_L0S_TX);

	/* Maximum Link Speed is write-once */
	pci_s_write_config32(dmi, DMI_LNKCAP,
			     (pci_s_read_config32(dmi, DMI_LNKCAP) &
			      ~PCI_EXP_LNKCAP_MLS) | 2);
	pci_s_write_config16(dmi, DMI_LNKCON2,
			     (pci_s_read_config16(dmi, DMI_LNKCON2) & ~0xf) | 2);

	printk(BIOS_DEBUG, "Retraining DMI at Gen2 speeds...\n");
	dmi_print_link_status(BIOS_DEBUG);

	dmi_retrain();
	dmi_print_link_status(BIOS_DEBUG);

	/* Retrain link again for DMI Gen2 speeds */
	dmi_retrain();
	dmi_print_link_status(BIOS_INFO);
}

/*
 * Device 0x11 hosts the PCH MS unit (8086:8d7c, named MROM in coreboot's
 * own devicetrees). Its function-hide register controls the functions of
 * that device, including the second storage complex at 0x11.4 / 0x11.5.
 */
#define PCH_MSUNIT_DEVFN	PCI_DEV(0, 0x11, 0)
#define MSUNIT_DEVFUNCHIDE	0xd4
#define MSUNIT_HIDE_SSATA	BIT(4)
#define MSUNIT_HIDE_SSATA2	BIT(5)

/*
 * The second storage complex is not wired on this class of board, yet it is
 * still enumerated after reset and Linux binds ata_piix to four ports that it
 * cannot reach. Both of its functions can be taken off the bus by their owner,
 * which leaves nothing for the payload or the OS to probe. This is separate
 * from the SATA#2 function at 0x1f.5 (PCH_DISABLE_SATA2); both are hidden on
 * B9, each through its own owner.
 */
static void ssata_disable(void)
{
	const u32 ids = pci_read_config32(PCH_MSUNIT_DEVFN, PCI_VENDOR_ID);

	if ((ids & 0xffff) != PCI_VID_INTEL || (ids >> 16) != PCH_MSUNIT_DID) {
		printk(BIOS_DEBUG, "sSATA: MS unit 8086:8d7c absent (%04x:%04x), cannot hide it\n",
		       ids & 0xffff, ids >> 16);
		return;
	}

	const u32 mask = MSUNIT_HIDE_SSATA | MSUNIT_HIDE_SSATA2;
	const u32 before = pci_read_config32(PCH_MSUNIT_DEVFN, MSUNIT_DEVFUNCHIDE);

	pci_or_config32(PCH_MSUNIT_DEVFN, MSUNIT_DEVFUNCHIDE, mask);

	const u32 after = pci_read_config32(PCH_MSUNIT_DEVFN, MSUNIT_DEVFUNCHIDE);
	printk(BIOS_DEBUG, "sSATA: MSDEVFUNCHIDE %08x -> %08x\n", before, after);
	if ((after & mask) != mask) {
		printk(BIOS_ERR, "sSATA: MS unit did not accept the hide bits\n");
		return;
	}

	if (pci_read_config16(PCI_DEV(0, 0x11, 4), PCI_VENDOR_ID) != 0xffff)
		printk(BIOS_DEBUG, "sSATA: 00:11.4 still visible after MS hide\n");
}

/* RTC state-machine recovery must precede memory initialization. */
void early_pch_init_grantley(void)
{
	const u32 id = pci_read_config32(PCH_LPC_DEV, PCI_VENDOR_ID);

	/* Also needed for client Lynx Point PCHs on HEDT boards (QD4: Q87). */
	if (!grantley_pch_is_supported(id & 0xffff, id >> 16))
		return;

	if (pci_read_config8(PCH_LPC_DEV, GEN_PMCON_3) & RTC_BATTERY_DEAD) {
		void *gcs = (void *)(uintptr_t)(CONFIG_FIXED_RCBA_MMIO_BASE + GCS);
		const u32 saved_gcs = read32(gcs);

		/* The RTC index/NMI mask is readable only in alternate access mode. */
		write32(gcs, saved_gcs | GCS_ALTERNATE_ACCESS);
		(void)read32(gcs);
		const u8 index = inb(RTC_BASE_PORT_BANK0);
		const u8 nmi = index & 0x80;
		write32(gcs, saved_gcs);
		(void)read32(gcs);

		outb(nmi | RTC_REG_A, RTC_BASE_PORT_BANK0);
		u8 value = inb(RTC_BASE_PORT_BANK0 + 1) & ~RTC_DIV_CTL;
		outb(value | RTC_DIV_RESET1, RTC_BASE_PORT_BANK0 + 1);

		outb(nmi | RTC_REG_B, RTC_BASE_PORT_BANK0);
		value = inb(RTC_BASE_PORT_BANK0 + 1);
		outb(value | RTC_SET, RTC_BASE_PORT_BANK0 + 1);

		outb(nmi | RTC_REG_A, RTC_BASE_PORT_BANK0);
		value = inb(RTC_BASE_PORT_BANK0 + 1) & ~RTC_DIV_CTL;
		outb(value | RTC_REF_CLCK_32KHZ, RTC_BASE_PORT_BANK0 + 1);

		outb(nmi | RTC_REG_B, RTC_BASE_PORT_BANK0);
		value = inb(RTC_BASE_PORT_BANK0 + 1);
		outb(value & ~RTC_SET, RTC_BASE_PORT_BANK0 + 1);
		outb(index, RTC_BASE_PORT_BANK0);

		/* Leave RTC_BATTERY_DEAD set for sb_rtc_init() and CMOS defaults. */
	}

	/* Clear only the early W1C status, preserving ME/reset/wake evidence. */
	write32((void *)(uintptr_t)(CONFIG_FIXED_RCBA_MMIO_BASE + PRSTS), BIT(4));

	/* Stock QD4 also runs the Wellsburg B0 SATA HSIO tables on its Q87. */
	program_hsio_sata_wbg_b0();
	if (CONFIG(WELLSBURG_DISABLE_SSATA))
		ssata_disable();

	const uint16_t pch_did = id >> 16;
	if (pch_did >= 0x8d40 && pch_did <= 0x8d5f)
		early_usb_init_wellsburg();

	/* The native path reaches this through early_pch_init_native(). */
	early_thermal_init();
}
