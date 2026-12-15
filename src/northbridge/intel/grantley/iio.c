/* SPDX-License-Identifier: GPL-2.0-only */

#include <arch/cpu.h>
#include <commonlib/helpers.h>
#include <console/console.h>
#include <cpu/intel/grantley/grantley.h>
#include <cpu/intel/grantley/grantley_routing.h>
#include <device/pci_def.h>
#include <device/pci_ids.h>
#include <device/pci_ops.h>
#include <device/pciexp.h>
#include "chip.h"
#include "iio.h"
#include "iio_phy.h"

/* Fields of the port link capability that the bifurcation decides. */
#define IIO_LNKCAP_PORT		(0xffU << 24)
#define IIO_LNKCAP_WIDTH	(0x3fU << 4)

#define IIO_BIFCTRL		0x190
#define IIO_BIFCTRL_LNKCFG	0x7
#define IIO_BIFCTRL_SBIF	(1 << 3)

/*
 * Out of reset the IIO ports stay in Detect until bifurcation is started. The
 * mode field is readable while the start bit is write-once: once a bifurcation
 * has been initiated, further writes of 1 to it are ignored. The Uncore PEIM
 * starts the links from its own setup data when it reaches its IIO phase, so
 * report the mode that is in effect instead of assuming ours was the one that
 * got programmed.
 */
static void iio_start_bifurcation(unsigned int stack, u8 cfg)
{
	const pci_devfn_t dev = PCI_DEV(0, stack, 0);
	u16 ctrl = pci_s_read_config16(dev, IIO_BIFCTRL);
	const u8 wanted = cfg & IIO_BIFCTRL_LNKCFG;
	const u8 current = ctrl & IIO_BIFCTRL_LNKCFG;

	if (current == wanted)
		printk(BIOS_DEBUG, "IIO: %02x.0 bifurcation mode %u\n", stack, current);
	else
		printk(BIOS_WARNING, "IIO: %02x.0 bifurcation already %u, %u has no effect\n",
		       stack, current, wanted);

	ctrl &= ~IIO_BIFCTRL_LNKCFG;
	ctrl |= wanted | IIO_BIFCTRL_SBIF;
	pci_s_write_config16(dev, IIO_BIFCTRL, ctrl);
}

/*
 * The reset value of the link capability has no port number and the smallest
 * width, so every root port would describe itself as port 0 running x4 no
 * matter how it is wired. The OS then takes a wider link for an overdriven
 * one and sizes bandwidth from the wrong ceiling. Stock firmware fills the
 * fields in from the bifurcation while the ports are still idle, and the
 * register is write-once until reset, so it has to happen before the links
 * leave Detect.
 */
static void iio_set_link_caps(unsigned int stack, const u8 *widths,
			      unsigned int ports, unsigned int first_port)
{
	for (unsigned int i = 0; i < ports; i++) {
		const pci_devfn_t dev = PCI_DEV(0, stack, i);
		u32 lnkcap;
		u16 cap;

		if (!widths[i])
			continue;

		cap = pci_s_find_capability(dev, PCI_CAP_ID_PCIE);
		if (!cap)
			continue;

		lnkcap = pci_s_read_config32(dev, cap + PCI_EXP_LNKCAP);
		lnkcap &= ~(IIO_LNKCAP_PORT | IIO_LNKCAP_WIDTH);
		lnkcap |= ((first_port + i) << 24) | (widths[i] << 4);
		pci_s_write_config32(dev, cap + PCI_EXP_LNKCAP, lnkcap);

		printk(BIOS_DEBUG, "IIO: %02x.%x port %u, %u lanes, lnkcap %08x\n",
		       stack, i, first_port + i, widths[i],
		       pci_s_read_config32(dev, cap + PCI_EXP_LNKCAP));
	}
}

/* UBOX misc function on the uncore bus: per-channel device hide registers. */
#define IIO_UBOX_MISC_DEVFN	PCI_DEV(grantley_uncore_bus(), 16, 7)
#define IIO_UBOX_DEVHIDE_CH0	0xb0
#define IIO_UBOX_DEVHIDE(ch)	(IIO_UBOX_DEVHIDE_CH0 + (ch) * 4)
#define IIO_DMA_DEV		4
#define IIO_DMA_CHANNELS	8
#define IIO_DEVHIDE_DMA_BIT	(1U << IIO_DMA_DEV)

static bool iio_dma_channel_present(unsigned int ch)
{
	const pci_devfn_t dev = PCI_DEV(0, IIO_DMA_DEV, ch);
	u16 id;

	if (pci_s_read_config16(dev, PCI_VENDOR_ID) != PCI_VID_INTEL)
		return false;

	id = pci_s_read_config16(dev, PCI_DEVICE_ID);
	return (id >= 0x2f20 && id <= 0x2f27) ||
	       (id >= 0x6f20 && id <= 0x6f27);
}

/*
 * Stock firmware defaults to disabling Crystal Beach DMA and hides 04.0-7
 * through the UBOX misc function (16.7), one register per channel with bit 4
 * selecting device 4. The PCU 30.3 DEVHIDE array is a different register and
 * does not hide these functions.
 */
static void iio_hide_dma_channels(void)
{
	const pci_devfn_t ubox = IIO_UBOX_MISC_DEVFN;
	unsigned int hidden = 0;

	for (unsigned int ch = 0; ch < IIO_DMA_CHANNELS; ch++) {
		u32 hide;

		if (!iio_dma_channel_present(ch))
			continue;

		hide = pci_s_read_config32(ubox, IIO_UBOX_DEVHIDE(ch));
		hide |= IIO_DEVHIDE_DMA_BIT;
		pci_s_write_config32(ubox, IIO_UBOX_DEVHIDE(ch), hide);

		if (!(pci_s_read_config32(ubox, IIO_UBOX_DEVHIDE(ch)) &
		      IIO_DEVHIDE_DMA_BIT)) {
			printk(BIOS_WARNING,
			       "IIO: DMA channel %u hide bit did not stick\n", ch);
			continue;
		}
		hidden++;
	}

	if (hidden)
		printk(BIOS_DEBUG, "IIO: hid %u DMA channel(s) via UBOX DEVHIDE\n",
		       hidden);
}

/* IIO DFX global function (bus 0, device 6, function 7) */
#define IIO_DFX_GLOBAL_DEV	PCI_DEV(0, 6, 7)
#define IIO_TSWCTL1		0x308
#define IIO_TSWCTL1_DISABLE_CB_WRHDR_SQUISH	(1 << 1)
#define IIO_TSWCTL1_DISABLE_RFOFREEZE		(1 << 0)
#define IIO_TSWCTL1_NP_PF_DISABLE_MASK		0x17c
#define IIO_TSWCTL0		0x30c
#define IIO_TSWCTL0_NP_PF_IOU0			(1 << 2)
/* FWDPROGRESS0_IIO_DFX_GLOBAL_REG */
#define IIO_FWDPROGRESS0	0x400
#define IIO_FWDPROGRESS0_ARB_TIMEOUT_MASK	(0xffff << 8)
#define IIO_FWDPROGRESS0_ARB_TIMEOUT_VAL	(0xff << 8)
#define IIO_FWDPROGRESS0_INBARB_BACKOFF		(0xf << 26)
/* SWDBGCTL0_IIO_DFX_GLOBAL_REG */
#define IIO_SWDBGCTL0		0x3c4
#define IIO_SWDBGCTL0_DFR_EN_INTREMAP		(1 << 27)
#define IIO_SWDBGCTL0_ENABLE_EXTENDED_VTSTF	(1 << 24)
/* R_DFX_HVM */
#define IIO_DFX_HVM		0x11c
#define IIO_DFX_HVM_CFG_INVALID_DEV_MMIO_CHK_DIS	(1 << 3)
/* R_CPU_CAPID2 on the uncore bus: PCIe disable fuses */
#define IIO_CAPIDS_DEVFN	PCI_DEV(grantley_uncore_bus(), 30, 3)
#define IIO_CPU_CAPID2		0x8c
#define IIO_CPU_CAPID2_PCIE_DISXPDEV	(0xfff << 3)
/* IRP_MISC_DFX0 on the IIO core */
#define IIO_CORE_DEVFN		PCI_DEV(0, 5, 0)
#define IIO_IRP_MISC_DFX0	0x800
#define IIO_IRP_MISC_DFX0_DISABLE_PF_ACK_BYPASS	(1U << 31)
#define IIO_IRP_MISC_DFX0_PF_SNP_RSP_HOLDOFF_MASK	0xf
#define IIO_IRP_MISC_DFX0_PF_SNP_RSP_HOLDOFF_VAL	6

static bool iio_has_early_np_pf_workaround(void)
{
	const u32 signature = cpuid_eax(1);

	return grantley_cpu_model(signature) == GRANTLEY_HASWELL_EP &&
	       (signature & 0xf) <= 1;
}

/*
 * Memory-to-memory DMA write traffic can wedge the Ubox lock FSM and hang
 * the IIO. Disable completion-buffer write-header squishing and RFO freeze;
 * the np_pf bits are only needed on Haswell-EP steppings up to B0, where
 * they work around an IRP hang with read/write conflicts.
 */
static void iio_apply_workarounds(void)
{
	const bool early = iio_has_early_np_pf_workaround();
	u32 tswctl1 = pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_TSWCTL1);
	u32 tswctl0 = pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_TSWCTL0);
	u32 fwdprog0, miscdfx0, swdbgctl0, capid2;
	u16 hvm;

	tswctl1 |= IIO_TSWCTL1_DISABLE_CB_WRHDR_SQUISH |
		   IIO_TSWCTL1_DISABLE_RFOFREEZE;
	if (early) {
		tswctl1 |= IIO_TSWCTL1_NP_PF_DISABLE_MASK;
		tswctl0 |= IIO_TSWCTL0_NP_PF_IOU0;
	} else {
		tswctl1 &= ~IIO_TSWCTL1_NP_PF_DISABLE_MASK;
		tswctl0 &= ~IIO_TSWCTL0_NP_PF_IOU0;
	}

	pci_s_write_config32(IIO_DFX_GLOBAL_DEV, IIO_TSWCTL1, tswctl1);
	pci_s_write_config32(IIO_DFX_GLOBAL_DEV, IIO_TSWCTL0, tswctl0);

	printk(BIOS_DEBUG, "IIO: tswctl1 %08x tswctl0 %08x\n",
	       pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_TSWCTL1),
	       pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_TSWCTL0));

	/*
	 * Completions can be starved at the head of the switch queue under
	 * load; limit the arbitration timeout and enable inbound arbiter
	 * backoff.
	 */
	fwdprog0 = pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_FWDPROGRESS0);
	fwdprog0 &= ~IIO_FWDPROGRESS0_ARB_TIMEOUT_MASK;
	fwdprog0 |= IIO_FWDPROGRESS0_ARB_TIMEOUT_VAL |
		    IIO_FWDPROGRESS0_INBARB_BACKOFF;
	pci_s_write_config32(IIO_DFX_GLOBAL_DEV, IIO_FWDPROGRESS0, fwdprog0);
	printk(BIOS_DEBUG, "IIO: fwdprogress0 %08x\n",
	       pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_FWDPROGRESS0));

	/* Drop the prefetch ack bypass path and hold snoop responses off. */
	miscdfx0 = pci_s_read_config32(IIO_CORE_DEVFN, IIO_IRP_MISC_DFX0);
	miscdfx0 &= ~IIO_IRP_MISC_DFX0_DISABLE_PF_ACK_BYPASS;
	miscdfx0 &= ~IIO_IRP_MISC_DFX0_PF_SNP_RSP_HOLDOFF_MASK;
	miscdfx0 |= IIO_IRP_MISC_DFX0_PF_SNP_RSP_HOLDOFF_VAL;
	pci_s_write_config32(IIO_CORE_DEVFN, IIO_IRP_MISC_DFX0, miscdfx0);
	printk(BIOS_DEBUG, "IIO: irp_misc_dfx0 %08x\n",
	       pci_s_read_config32(IIO_CORE_DEVFN, IIO_IRP_MISC_DFX0));

	/*
	 * Enable interrupt remapping in the DFR block. Steppings up to B0
	 * also need extended VTSTF disabled.
	 */
	swdbgctl0 = pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_SWDBGCTL0);
	swdbgctl0 |= IIO_SWDBGCTL0_DFR_EN_INTREMAP;
	if (early)
		swdbgctl0 &= ~IIO_SWDBGCTL0_ENABLE_EXTENDED_VTSTF;
	pci_s_write_config32(IIO_DFX_GLOBAL_DEV, IIO_SWDBGCTL0, swdbgctl0);
	printk(BIOS_DEBUG, "IIO: swdbgctl0 %08x\n",
	       pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_SWDBGCTL0));

	/*
	 * Do not hide D1:F0 on parts with reduced PCIe lanes; the CAPID2
	 * fuses distinguish those SKUs from full-width parts.
	 */
	capid2 = pci_s_read_config32(IIO_CAPIDS_DEVFN, IIO_CPU_CAPID2);
	hvm = pci_s_read_config16(IIO_DFX_GLOBAL_DEV, IIO_DFX_HVM);
	if (capid2 & IIO_CPU_CAPID2_PCIE_DISXPDEV)
		hvm &= ~IIO_DFX_HVM_CFG_INVALID_DEV_MMIO_CHK_DIS;
	else
		hvm |= IIO_DFX_HVM_CFG_INVALID_DEV_MMIO_CHK_DIS;
	pci_s_write_config16(IIO_DFX_GLOBAL_DEV, IIO_DFX_HVM, hvm);
	printk(BIOS_DEBUG, "IIO: capid2 %08x dfx_hvm %04x\n", capid2,
	       pci_s_read_config16(IIO_DFX_GLOBAL_DEV, IIO_DFX_HVM));
}

void grantley_iio_init(const struct northbridge_intel_grantley_config *cfg)
{
	iio_hide_dma_channels();

	if (!cfg->start_iio_links)
		return;

	/* The workarounds and receivers have to be set up before the links start training. */
	iio_apply_workarounds();
	grantley_iio_phy_init();

	/*
	 * Widths each function of a stack ends up with, indexed by the
	 * bifurcation mode. A zero marks a function the mode disables.
	 *
	 * Functions follow the lane groups, not the ports: fn0 carries lanes
	 * 0-3, fn1 lanes 4-7, fn2 lanes 8-11 and fn3 lanes 12-15. A port that
	 * spans eight lanes therefore lands on fn0 and fn2, and fn1 stays
	 * unused, which is also how the board numbers its ports.
	 */
	static const u8 iou_x16[IIO_BIFURCATE_X16 + 1][4] = {
		[IIO_BIFURCATE_X4X4X4X4] = { 4, 4, 4, 4 },
		[IIO_BIFURCATE_X4X4X8] = { 4, 4, 8, 0 },
		[IIO_BIFURCATE_X8X4X4] = { 8, 0, 4, 4 },
		[IIO_BIFURCATE_X8X8] = { 8, 0, 8, 0 },
		[IIO_BIFURCATE_X16] = { 16, 0, 0, 0 },
	};
	static const u8 iou_x8[][2] = {
		[IIO_BIFURCATE_X4X4] = { 4, 4 },
		[IIO_BIFURCATE_X8] = { 8, 0 },
	};

	if (cfg->iou2_bifurcation < ARRAY_SIZE(iou_x8))
		iio_set_link_caps(1, iou_x8[cfg->iou2_bifurcation],
				  ARRAY_SIZE(iou_x8[0]), 1);
	if (cfg->iou0_bifurcation < ARRAY_SIZE(iou_x16))
		iio_set_link_caps(2, iou_x16[cfg->iou0_bifurcation],
				  ARRAY_SIZE(iou_x16[0]), 3);
	if (cfg->iou1_bifurcation < ARRAY_SIZE(iou_x16))
		iio_set_link_caps(3, iou_x16[cfg->iou1_bifurcation],
				  ARRAY_SIZE(iou_x16[0]), 7);

	iio_start_bifurcation(1, cfg->iou2_bifurcation);
	iio_start_bifurcation(2, cfg->iou0_bifurcation);
	iio_start_bifurcation(3, cfg->iou1_bifurcation);

	/*
	 * The links train asynchronously while postcar and ramstage load;
	 * enumeration polls the ports for a ready link.
	 */
}
