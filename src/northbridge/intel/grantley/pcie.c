/* SPDX-License-Identifier: GPL-2.0-only */

#include <device/device.h>
#include <device/pci.h>
#include <device/pci_ids.h>
#include <device/pciexp.h>

/* Preserve the generic PCIe bridge's lack of subsystem-ID programming. */
static struct pci_operations iio_root_port_pci_ops = {
	.set_subsystem = NULL,
};

static struct device_operations iio_root_port_ops = {
	.read_resources = pci_bus_read_resources,
	.set_resources = pci_dev_set_resources,
	.enable_resources = pci_bus_enable_resources,
	.scan_bus = pciexp_scan_bridge,
	.reset_bus = pci_bus_reset,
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
