/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <acpi/acpi_device.h>
#include <acpi/acpigen.h>
#include <acpi/acpigen_pci.h>
#include <commonlib/helpers.h>
#include <console/console.h>
#include <delay.h>
#include <device/device.h>
#include <device/pci.h>
#include <device/pci_ids.h>
#include <device/pci_ops.h>
#include <device/pciexp.h>
#include <stdio.h>
#include <stdlib.h>
#include <timer.h>
#include "chip.h"

#define IIO_PCI_EXP_LNKCTL2	0x30
#define  IIO_LNKCTL2_TLS		0x000f
#define  IIO_LNKSTA_CLS		0x000f
#define  IIO_LNKSTA_NLW		0x03f0
#define  IIO_RTCAP_CRSSV		0x0001
/*
 * Discovery window shared by all ports, counted from the first scan. The links
 * need up to 400 ms to train after bifurcation is started and another 200 ms
 * for Gen3 equalization. Bifurcation is started in romstage, so the window
 * covers both even when ramstage reaches the ports early. An empty port uses
 * up the shared window, so it must not be shorter than the training time. An
 * explicit retrain gets the longer timeout below.
 */
#define IIO_LINK_DISCOVERY_TIMEOUT_MS	600
#define IIO_LINK_TIMEOUT_MS		1000

static struct device_operations iio_root_port_ops;
static struct stopwatch iio_initial_link_deadline;
static bool iio_initial_link_deadline_set;

static void iio_disable_aspm(struct device *dev)
{
	const unsigned int cap = pci_find_capability(dev, PCI_CAP_ID_PCIE);

	dev->disable_pcie_aspm = true;
	if (cap)
		pci_and_config16(dev, cap + PCI_EXP_LNKCTL, ~0x3);
}

static bool iio_link_ready(struct device *rp, unsigned int cap)
{
	const u16 lnksta = pci_read_config16(rp, cap + PCI_EXP_LNKSTA);

	return lnksta != 0xffff && !(lnksta & PCI_EXP_LNKSTA_LT) &&
		(lnksta & IIO_LNKSTA_CLS) && (lnksta & IIO_LNKSTA_NLW);
}

static bool iio_wait_for_link(struct device *rp, unsigned int cap, struct stopwatch *sw)
{
	do {
		if (iio_link_ready(rp, cap))
			return true;
		udelay(100);
	} while (!stopwatch_expired(sw));

	printk(BIOS_DEBUG, "%s: link not ready, LnkSta=%04x after %ld ms\n",
	       dev_path(rp), pci_read_config16(rp, cap + PCI_EXP_LNKSTA),
	       (long)stopwatch_duration_msecs(sw));
	return false;
}

static void iio_train_link(struct device *rp, unsigned int cap, u32 lnkcap)
{
	static const unsigned int link_speed[] = { 0, 2500, 5000, 8000, 16000 };
	const unsigned int target = lnkcap & PCI_EXP_LNKCAP_MLS;
	u16 lnksta = pci_read_config16(rp, cap + PCI_EXP_LNKSTA);
	struct stopwatch sw;

	if (!iio_link_ready(rp, cap) || (lnksta & IIO_LNKSTA_CLS) >= target)
		return;

	/* Change only Link Control 2, not the adjacent Link Status 2 register. */
	const u16 lnkctl2 = pci_read_config16(rp, cap + IIO_PCI_EXP_LNKCTL2);
	pci_write_config16(rp, cap + IIO_PCI_EXP_LNKCTL2, (lnkctl2 & ~IIO_LNKCTL2_TLS) | target);
	pci_or_config16(rp, cap + PCI_EXP_LNKCTL, PCI_EXP_LNKCTL_RL);
	stopwatch_init_msecs_expire(&sw, IIO_LINK_TIMEOUT_MS);
	if (!iio_wait_for_link(rp, cap, &sw)) {
		pci_write_config16(rp, cap + IIO_PCI_EXP_LNKCTL2, lnkctl2);
		printk(BIOS_WARNING, "%s: retrain timed out, restored Link Control 2\n",
		       dev_path(rp));
		return;
	}

	lnksta = pci_read_config16(rp, cap + PCI_EXP_LNKSTA);
	const unsigned int cls = lnksta & IIO_LNKSTA_CLS;
	printk(BIOS_INFO, "%s: link at %u MT/s x%u, target %u MT/s\n", dev_path(rp),
	       cls < ARRAY_SIZE(link_speed) ? link_speed[cls] : 0,
	       (lnksta & IIO_LNKSTA_NLW) >> 4,
	       target < ARRAY_SIZE(link_speed) ? link_speed[target] : 0);
}

static bool iio_wait_for_endpoint(struct bus *bus, unsigned int cap, u32 lnkcap)
{
	struct device *rp = bus->dev;
	const pci_devfn_t endpoint = PCI_DEV((bus->segment_group << 8) | bus->secondary, 0, 0);
	const u16 rootctl = pci_read_config16(rp, cap + PCI_EXP_RTCTL);
	struct stopwatch sw;
	u16 vendor = 0xffff;
	bool ready = false;

	/* Expose CRS to the polling loop instead of letting hardware retry it. */
	if (pci_read_config16(rp, cap + PCI_EXP_RTCAP) & IIO_RTCAP_CRSSV)
		pci_or_config16(rp, cap + PCI_EXP_RTCTL, PCI_EXP_RTCTL_CRSSVE);

	stopwatch_init_msecs_expire(&sw, IIO_LINK_TIMEOUT_MS);
	do {
		if (iio_link_ready(rp, cap)) {
			vendor = pci_s_read_config16(endpoint, PCI_VENDOR_ID);
			/* Vendor ID 1 is Configuration Request Retry Status, not a device. */
			if (vendor != 0 && vendor != 0xffff && vendor != 1) {
				ready = true;
				break;
			}
		}
		udelay(100);
	} while (!stopwatch_expired(&sw));

	pci_write_config16(rp, cap + PCI_EXP_RTCTL, rootctl);
	if (ready && (lnkcap & PCI_EXP_LNKCAP_DLLLARC) &&
	    !(pci_read_config16(rp, cap + PCI_EXP_LNKSTA) & PCI_EXP_LNKSTA_DLLLA))
		printk(BIOS_DEBUG, "%s: endpoint responds despite DLLLA being clear\n",
		       dev_path(rp));
	stopwatch_tick(&sw);
	printk(ready ? BIOS_DEBUG : BIOS_WARNING,
	       "%s: endpoint %s, vendor %04x after %ld ms\n", dev_path(rp),
	       ready ? "ready" : "not ready", vendor, (long)stopwatch_duration_msecs(&sw));
	return ready;
}

static void iio_scan_bus(struct bus *bus, unsigned int min_devfn, unsigned int max_devfn)
{
	struct device *rp = bus->dev;
	const unsigned int cap = pci_find_capability(rp, PCI_CAP_ID_PCIE);

	if (!cap)
		return;
	const u32 lnkcap = pci_read_config32(rp, cap + PCI_EXP_LNKCAP);
	if (pci_read_config16(rp, cap + PCI_EXP_LNKCTL) & PCI_EXP_LNKCTL_LD)
		return;
	if (!iio_wait_for_link(rp, cap, &iio_initial_link_deadline))
		return;

	if (!iio_wait_for_endpoint(bus, cap, lnkcap))
		return;

	pciexp_scan_bus(bus, min_devfn, max_devfn);

	/* Do not let an optional speed upgrade decide whether a device is discovered. */
	iio_train_link(rp, cap, lnkcap);
	iio_wait_for_endpoint(bus, cap, lnkcap);
}

static void iio_scan_bridge(struct device *dev)
{
	const struct device *domain = dev_get_domain(dev);
	const struct northbridge_intel_grantley_config *cfg = domain ? domain->chip_info : NULL;

	/* Opt-in from the devicetree: keep CPU root-port ASPM off. */
	if (cfg && cfg->disable_pcie_aspm)
		iio_disable_aspm(dev);

	/*
	 * A board that starts the links has to wait for them somewhere; boards that
	 * leave training to the Uncore PEIM only need this when the readiness quirk
	 * is opted into.
	 */
	if (!cfg || !(cfg->start_iio_links || cfg->iio_readiness_quirk)) {
		pciexp_scan_bridge(dev);
		return;
	}

	/*
	 * grantley_iio_init() started all stacks in romstage. Share a deadline
	 * rather than restarting the discovery window for every empty port.
	 */
	if (!iio_initial_link_deadline_set) {
		stopwatch_init_msecs_expire(&iio_initial_link_deadline,
					    IIO_LINK_DISCOVERY_TIMEOUT_MS);
		iio_initial_link_deadline_set = true;
	}

	/* The callback runs after bus routing is installed, before child probing. */
	do_pci_scan_bridge(dev, iio_scan_bus);
}

static const char *iio_root_port_acpi_name(const struct device *dev)
{
	if (!is_pci(dev) || !dev->upstream)
		return NULL;

	/* Only direct children inherit this port's naming callback. */
	if (dev->upstream->dev && dev->upstream->dev->ops == &iio_root_port_ops)
		return dev->name;

	if (dev->upstream->secondary != 0)
		return NULL;

	/* Keep CPU IIO ports separate from the PCH's RP01..RP08 namespace. */
	switch (dev->path.pci.devfn) {
	case PCI_DEVFN(1, 0): return "IIO0";
	case PCI_DEVFN(1, 1): return "IIO1";
	case PCI_DEVFN(2, 0): return "IIO2";
	case PCI_DEVFN(2, 1): return "IIO3";
	case PCI_DEVFN(2, 2): return "IIO4";
	case PCI_DEVFN(2, 3): return "IIO5";
	case PCI_DEVFN(3, 0): return "IIO6";
	case PCI_DEVFN(3, 1): return "IIO7";
	case PCI_DEVFN(3, 2): return "IIO8";
	case PCI_DEVFN(3, 3): return "IIO9";
	default: return NULL;
	}
}

static void iio_root_port_init(struct device *dev)
{
	struct device *child = NULL;

	while ((child = dev_bus_each_child(dev->downstream, child))) {
		if (!is_pci(child) || !child->enabled)
			continue;

		/* As on Xeon SP, give each PCI function a distinct ACPI name. */
		char *name = xmalloc(ACPI_NAME_BUFFER_SIZE);
		snprintf(name, ACPI_NAME_BUFFER_SIZE, "DC%02X", child->path.pci.devfn);
		child->name = name;
	}
}

/* Legacy INTx routing of each root port, ordered INTA..INTD. */
static const u8 iio_root_port_gsi[][4] = {
	{ 0x1a, 0x1c, 0x1d, 0x1e }, /* IIO0 */
	{ 0x1b, 0x1e, 0x1c, 0x1d }, /* IIO1 */
	{ 0x20, 0x24, 0x25, 0x26 }, /* IIO2 */
	{ 0x21, 0x25, 0x26, 0x24 }, /* IIO3 */
	{ 0x22, 0x25, 0x24, 0x26 }, /* IIO4 */
	{ 0x23, 0x24, 0x26, 0x25 }, /* IIO5 */
	{ 0x28, 0x2c, 0x2d, 0x2e }, /* IIO6 */
	{ 0x29, 0x2d, 0x2e, 0x2c }, /* IIO7 */
	{ 0x2a, 0x2d, 0x2c, 0x2e }, /* IIO8 */
	{ 0x2b, 0x2c, 0x2e, 0x2d }, /* IIO9 */
};

static int iio_root_port_index(const struct device *dev)
{
	const unsigned int slot = PCI_SLOT(dev->path.pci.devfn);
	const unsigned int func = PCI_FUNC(dev->path.pci.devfn);

	if (slot == 1 && func <= 1)
		return func;
	if (slot >= 2 && slot <= 3 && func <= 3)
		return 2 + (slot - 2) * 4 + func;

	return -1;
}

static void iio_root_port_fill_ssdt(const struct device *dev)
{
	const char *scope;
	const char *name;
	int index;
	struct device *child = NULL;

	if (!dev->enabled)
		return;

	index = iio_root_port_index(dev);
	if (index < 0)
		return;

	scope = acpi_device_scope(dev);
	name = acpi_device_name(dev);
	if (!scope || !name)
		return;

	acpigen_write_scope(scope);
	acpigen_write_device(name);
	acpigen_write_ADR_pci_device(dev);

	/*
	 * The entries cover device 0 on the secondary bus, using all functions
	 * and the root port's fixed pin-to-GSI mapping.
	 */
	acpigen_write_method("_PRT", 0);
	acpigen_emit_byte(RETURN_OP);
	acpigen_write_package(4);
	for (unsigned int pin = 0; pin < ARRAY_SIZE(iio_root_port_gsi[index]); pin++)
		acpigen_write_PRT_GSI_entry(0, pin, iio_root_port_gsi[index][pin]);
	acpigen_pop_len(); /* Package */
	acpigen_pop_len(); /* Method */

	while ((child = dev_bus_each_child(dev->downstream, child))) {
		if (!is_pci(child) || !child->enabled)
			continue;
		name = acpi_device_name(child);
		if (!name)
			continue;
		acpigen_write_device(name);
		acpigen_write_ADR_pci_device(child);
		acpigen_write_device_end();
	}

	acpigen_write_device_end();
	acpigen_write_scope_end();
}

/* Preserve the generic PCIe bridge's lack of subsystem-ID programming. */
static struct pci_operations iio_root_port_pci_ops = {
	.set_subsystem = NULL,
};

static struct device_operations iio_root_port_ops = {
	.read_resources = pci_bus_read_resources,
	.set_resources = pci_dev_set_resources,
	.enable_resources = pci_bus_enable_resources,
	.init = iio_root_port_init,
	.scan_bus = iio_scan_bridge,
	.reset_bus = pci_bus_reset,
	.acpi_name = iio_root_port_acpi_name,
	.acpi_fill_ssdt = iio_root_port_fill_ssdt,
	.ops_pci = &iio_root_port_pci_ops,
};

static const unsigned short iio_root_port_ids[] = {
	/* Haswell-EP: ports 1A..1B, 2A..2D and 3A..3D. */
	0x2f02, 0x2f03, 0x2f04, 0x2f05, 0x2f06,
	0x2f07, 0x2f08, 0x2f09, 0x2f0a, 0x2f0b,
	/* Broadwell-EP: the same IIO port layout. */
	0x6f02, 0x6f03, 0x6f04, 0x6f05, 0x6f06,
	0x6f07, 0x6f08, 0x6f09, 0x6f0a, 0x6f0b,
	0
};

static const struct pci_driver iio_root_port_driver __pci_driver = {
	.ops = &iio_root_port_ops,
	.vendor = PCI_VID_INTEL,
	.devices = iio_root_port_ids,
};
