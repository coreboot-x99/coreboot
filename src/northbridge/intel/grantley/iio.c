/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/helpers.h>
#include <console/console.h>
#include <cpu/intel/grantley/grantley_routing.h>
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

/* IIO DFX global function (bus 0, device 6, function 7) */
#define IIO_DFX_GLOBAL_DEV	PCI_DEV(0, 6, 7)
/* TSWCTL1_IIO_DFX_GLOBAL_REG, HSX reset value 0x000083fc */
#define IIO_TSWCTL1		0x308
#define IIO_TSWCTL1_DISABLE_CB_WRHDR_SQUISH	(1 << 1)
#define IIO_TSWCTL1_DISABLE_RFOFREEZE		(1 << 0)
#define IIO_TSWCTL1_NP_PF_DISABLE_MASK		(0x3f << 2)
/* FWDPROGRESS0_IIO_DFX_GLOBAL_REG */
#define IIO_FWDPROGRESS0	0x400
#define IIO_FWDPROGRESS0_ARB_TIMEOUT_MASK	(0xffff << 8)
#define IIO_FWDPROGRESS0_ARB_TIMEOUT_VAL	(0xff << 8)
#define IIO_FWDPROGRESS0_INBARB_BACKOFF		(0xf << 26)
/* R_CC_TX_CTL */
#define IIO_CC_TX_CTL		0x638
#define IIO_CC_TX_CTL_TX_RXDET			(1 << 1)
/* SWDBGCTL0_IIO_DFX_GLOBAL_REG */
#define IIO_SWDBGCTL0		0x3c4
#define IIO_SWDBGCTL0_DFR_EN_INTREMAP		(1 << 27)
/* R_DFX_HVM */
#define IIO_DFX_HVM		0x11c
#define IIO_DFX_HVM_CFG_INVALID_DEV_MMIO_CHK_DIS	(1 << 3)
/* R_CPU_CAPID2, PCIe disable fuses on the uncore bus */
#define IIO_CAPIDS_DEVFN	PCI_DEV(grantley_uncore_bus(), 30, 3)
#define IIO_CPU_CAPID2		0x8c
#define IIO_CPU_CAPID2_PCIE_DISXPDEV	(0xfff << 3)
/* IRP MISC registers on the IIO core (device 5) */
#define IIO_CORE_DEVFN		PCI_DEV(0, 5, 0)
#define IIO_CORE_RAS_DEVFN	PCI_DEV(0, 5, 2)
#define IIO_IRP_MISC_DFX0	0x800
#define IIO_IRP_MISC_DFX0_DISABLE_PF_ACK_BYPASS	(1 << 31)
#define IIO_IRP_MISC_DFX0_PF_SNP_RSP_HOLDOFF_MASK	0xf
#define IIO_IRP_MISC_DFX0_PF_SNP_RSP_HOLDOFF_VAL	6
/* ERRPINDAT_IIO_RAS_REG */
#define IIO_ERRPINDAT		0xac
#define IIO_ERRPINDAT_PIN012	0x7

static void iio_apply_hang_workarounds(void)
{
	u32 tswctl1 = pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_TSWCTL1);
	u32 fwdprog0, miscdfx0, cctxctl, swdbgctl0, hvm, errpindat, capid2;

	/*
	 * On C0 and newer stock firmware also clears the np_pf_disable_global
	 * bits (their reset value of 1 is only wanted on the earliest
	 * steppings, where it works around an IRP hang with Rd/Wr
	 * conflicts).
	 */
	tswctl1 &= ~IIO_TSWCTL1_NP_PF_DISABLE_MASK;
	tswctl1 |= IIO_TSWCTL1_DISABLE_CB_WRHDR_SQUISH |
		   IIO_TSWCTL1_DISABLE_RFOFREEZE;
	pci_s_write_config32(IIO_DFX_GLOBAL_DEV, IIO_TSWCTL1, tswctl1);

	printk(BIOS_DEBUG, "IIO: tswctl1 %08x\n",
	       pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_TSWCTL1));

	/*
	 * Completions can be starved at the head of the switch queue under
	 * load; stock firmware limits the arbitration timeout and backs the
	 * inbound arbiter off on every Haswell-EP stepping.
	 */
	fwdprog0 = pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_FWDPROGRESS0);
	fwdprog0 &= ~IIO_FWDPROGRESS0_ARB_TIMEOUT_MASK;
	fwdprog0 |= IIO_FWDPROGRESS0_ARB_TIMEOUT_VAL |
		    IIO_FWDPROGRESS0_INBARB_BACKOFF;
	pci_s_write_config32(IIO_DFX_GLOBAL_DEV, IIO_FWDPROGRESS0, fwdprog0);

	printk(BIOS_DEBUG, "IIO: fwdprogress0 %08x\n",
	       pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_FWDPROGRESS0));

	/*
	 * disable_pf_ack_bypass_path must be cleared;
	 * p_pf_snp_rsp_holdoff_cnt follows the reference default of 6.
	 */
	miscdfx0 = pci_s_read_config32(IIO_CORE_DEVFN, IIO_IRP_MISC_DFX0);
	miscdfx0 &= ~IIO_IRP_MISC_DFX0_DISABLE_PF_ACK_BYPASS;
	miscdfx0 &= ~IIO_IRP_MISC_DFX0_PF_SNP_RSP_HOLDOFF_MASK;
	miscdfx0 |= IIO_IRP_MISC_DFX0_PF_SNP_RSP_HOLDOFF_VAL;
	pci_s_write_config32(IIO_CORE_DEVFN, IIO_IRP_MISC_DFX0, miscdfx0);

	printk(BIOS_DEBUG, "IIO: irp_misc_dfx0 %08x\n",
	       pci_s_read_config32(IIO_CORE_DEVFN, IIO_IRP_MISC_DFX0));

	/*
	 * TxRxDetect must alternate between the P and N legs
	 * instead of polling only the P leg.
	 */
	cctxctl = pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_CC_TX_CTL);
	cctxctl |= IIO_CC_TX_CTL_TX_RXDET;
	pci_s_write_config32(IIO_DFX_GLOBAL_DEV, IIO_CC_TX_CTL, cctxctl);

	printk(BIOS_DEBUG, "IIO: cc_tx_ctl %08x\n",
	       pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_CC_TX_CTL));

	/* Permanent workaround: dfr_en_intremap must be set. */
	swdbgctl0 = pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_SWDBGCTL0);
	swdbgctl0 |= IIO_SWDBGCTL0_DFR_EN_INTREMAP;
	pci_s_write_config32(IIO_DFX_GLOBAL_DEV, IIO_SWDBGCTL0, swdbgctl0);

	printk(BIOS_DEBUG, "IIO: swdbgctl0 %08x\n",
	       pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_SWDBGCTL0));

	/*
	 * On SKUs with reduced PCIe lanes D1:F0
	 * must not be hidden, otherwise the chicken bit is set. The
	 * PCIE_DISXPDEV fuses tell the two cases apart.
	 */
	capid2 = pci_s_read_config32(IIO_CAPIDS_DEVFN, IIO_CPU_CAPID2);
	hvm = pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_DFX_HVM);
	if (capid2 & IIO_CPU_CAPID2_PCIE_DISXPDEV)
		hvm &= ~IIO_DFX_HVM_CFG_INVALID_DEV_MMIO_CHK_DIS;
	else
		hvm |= IIO_DFX_HVM_CFG_INVALID_DEV_MMIO_CHK_DIS;
	pci_s_write_config32(IIO_DFX_GLOBAL_DEV, IIO_DFX_HVM, hvm);

	printk(BIOS_DEBUG, "IIO: capid2 %08x dfx_hvm %08x\n", capid2,
	       pci_s_read_config32(IIO_DFX_GLOBAL_DEV, IIO_DFX_HVM));

	/*
	 * The default value of the error pin data register
	 * leaves the platform error pins unusable.
	 */
	errpindat = pci_s_read_config32(IIO_CORE_RAS_DEVFN, IIO_ERRPINDAT);
	errpindat |= IIO_ERRPINDAT_PIN012;
	pci_s_write_config32(IIO_CORE_RAS_DEVFN, IIO_ERRPINDAT, errpindat);

	printk(BIOS_DEBUG, "IIO: errpindat %08x\n",
	       pci_s_read_config32(IIO_CORE_RAS_DEVFN, IIO_ERRPINDAT));
}

void grantley_iio_init(const struct northbridge_intel_grantley_config *cfg)
{
	if (!cfg->start_iio_links)
		return;

	/* The workarounds and receivers have to be set up before the links start training. */
	iio_apply_hang_workarounds();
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
