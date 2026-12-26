/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef NORTHBRIDGE_INTEL_GRANTLEY_DDIO_H
#define NORTHBRIDGE_INTEL_GRANTLEY_DDIO_H

#include <types.h>

u32 grantley_ddio_probe(u32 signature, u32 lpc);
void grantley_ddio_configure(u32 signature, u32 lpc, u32 initial);
void grantley_ddio_report(u32 signature);

#endif /* NORTHBRIDGE_INTEL_GRANTLEY_DDIO_H */
