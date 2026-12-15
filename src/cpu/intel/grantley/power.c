/* SPDX-License-Identifier: GPL-2.0-only */

#include <console/console.h>
#include <cpu/cpu.h>
#include <cpu/intel/common/common.h>
#include <cpu/intel/speedstep.h>
#include <cpu/x86/msr.h>
#include "grantley.h"

#define MSR_PLATFORM_INFO		0xce
#define MSR_IA32_PERF_CTL		0x199
#define MSR_MISC_PWR_MGMT		0x1aa
#define MSR_POWER_CTL			0x1fc
#define MSR_PKG_POWER_LIMIT		0x610
#define MSR_PKG_POWER_SKU		0x614

#define MONITOR_FSM_ENABLE		BIT(18)
#define CST_IO_MWAIT_REDIRECTION		BIT(10)
#define CST_CONFIG_LOCK			BIT(15)
#define SINGLE_PCTL_ENABLE		BIT(0)
#define MISC_PWR_MGMT_LOCK		BIT(13)
#define POWER_CTL_SAPM_IMC_C2_POLICY	BIT(2)
#define POWER_CTL_EPB_ENABLE		BIT(18)
#define PLATFORM_INFO_TDP_PROGRAMMABLE	BIT(29)
#define PKG_POWER_LIMIT_MASK		0x7fff
#define PKG_POWER_LIMIT_ENABLE		BIT(15)
#define PKG_POWER_LIMIT_CLAMP		BIT(16)
#define PKG_POWER_LIMIT_TIME_SHIFT	17
#define PKG_POWER_LIMIT_TIME_BITS	(0x7fU << PKG_POWER_LIMIT_TIME_SHIFT)
#define PKG_POWER_LIMIT_LOCK		BIT(31)
#define PKG_POWER_LIMIT_FIELD_MASK	(PKG_POWER_LIMIT_MASK | PKG_POWER_LIMIT_ENABLE | \
					 PKG_POWER_LIMIT_CLAMP | PKG_POWER_LIMIT_TIME_BITS)
/* Reverse-engineered Grantley PPM defaults: 1 s PL1, non-zero PL2 window. */
#define PKG_POWER_LIMIT_PL1_TIME	0x0a
#define PKG_POWER_LIMIT_PL2_TIME	0x03 /* Observed firmware default. */
#define PKG_POWER_LIMIT_PL2_TDP_PERCENT	120 /* Observed firmware default. */

/*
 * Keep the Xeon SP split between per-CPU setup and package handoff, but use
 * the C-state MSR layout that this platform's firmware uses.
 */
static void configure_c_states(uint32_t features)
{
	msr_t msr;

	if (features & BIT(3)) {
		msr = rdmsr(IA32_MISC_ENABLE);
		msr.lo |= MONITOR_FSM_ENABLE;
		wrmsr(IA32_MISC_ENABLE, msr);
	}

	msr = rdmsr(MSR_PKG_CST_CONFIG_CONTROL);
	if (!(msr.lo & CST_CONFIG_LOCK)) {
		/* _CST uses native MWAIT, not I/O-to-MWAIT redirection. */
		if (msr.lo & CST_IO_MWAIT_REDIRECTION) {
			msr.lo &= ~CST_IO_MWAIT_REDIRECTION;
			wrmsr(MSR_PKG_CST_CONFIG_CONTROL, msr);
		}
	}
	/* Preserve the existing package limit and demotion; do not enable package C6. */

	msr = rdmsr(MSR_POWER_CTL);
	/* Leave the IMC C2 policy disabled: the memory PLL remains on. */
	/* Preserve automatic C1E policy; native MWAIT C1E is independent. */
	msr.lo &= ~POWER_CTL_SAPM_IMC_C2_POLICY;
	/* Expose IA32_ENERGY_PERF_BIAS and its CPUID bit, as on Haswell. */
	msr.lo |= POWER_CTL_EPB_ENABLE;
	wrmsr(MSR_POWER_CTL, msr);
}

static void configure_p_states(uint32_t features)
{
	msr_t msr;
	uint32_t ratio;

	if (!(features & BIT(7)))
		return;

	msr = rdmsr(MSR_MISC_PWR_MGMT);
	if (!(msr.lo & MISC_PWR_MGMT_LOCK)) {
		/* Hardware coordinates package requests; _PSD reads this actual bit. */
		msr.lo &= ~SINGLE_PCTL_ENABLE;
		wrmsr(MSR_MISC_PWR_MGMT, msr);
	}

	/* Start at the fused non-turbo ratio, without changing turbo limits. */
	ratio = rdmsr(MSR_PLATFORM_INFO).lo & 0xff00;
	if (ratio) {
		msr = rdmsr(MSR_IA32_PERF_CTL);
		msr.lo = (msr.lo & ~0xff00) | ratio;
		wrmsr(MSR_IA32_PERF_CTL, msr);
	}
}

bool grantley_cpu_pm_supported(void)
{
	const uint32_t signature = cpuid_eax(1);

	switch (grantley_cpu_model(signature)) {
	case GRANTLEY_HASWELL_EP:
		/* Pre-production HSX steppings lack the DDR crossover policy. */
		return (signature & 0xf) >= 2;
	case GRANTLEY_BROADWELL_EP:
		/*
		 * Broadwell-EP exposes the same C/P-state MSRs and PCU mailboxes;
		 * the package-level SAPM and PCU misc policy is selected by model
		 * and stepping in pcu.c.
		 */
		return true;
	default:
		return false;
	}
}

void grantley_configure_cpu_pm(void)
{
	const uint32_t features = cpu_get_feature_flags_ecx();

	if (!grantley_cpu_pm_supported())
		return;
	configure_c_states(features);
	configure_p_states(features);
	printk(BIOS_DEBUG, "Grantley: CPU%u PM CST=%08x POWER_CTL=%08x MISC_PWR=%08x\n",
	       (unsigned int)cpu_index(), rdmsr(MSR_PKG_CST_CONFIG_CONTROL).lo,
	       rdmsr(MSR_POWER_CTL).lo, rdmsr(MSR_MISC_PWR_MGMT).lo);
}

/*
 * Called once on the BSP before CPL3. Program the package RAPL limits from
 * the fused SKU TDP using the observed Grantley PPM policy: PL1 = TDP for 1 s,
 * PL2 = 120% TDP with the non-zero default window, both enabled and clamped.
 * Reverse-engineered firmware behavior: these are always programmed when TDP
 * limits are programmable, including when a previous stage left PL2 or the
 * time windows uninitialized.
 */
void grantley_configure_package_power_limit(void)
{
	const uint32_t signature = cpuid_eax(1);
	msr_t limit = rdmsr(MSR_PKG_POWER_LIMIT);
	const uint32_t tdp = rdmsr(MSR_PKG_POWER_SKU).lo & PKG_POWER_LIMIT_MASK;
	uint32_t pl1, pl2, expected_lo, expected_hi;

	printk(BIOS_DEBUG,
	       "Grantley: PKG_POWER_LIMIT before=%08x:%08x, SKU TDP raw=%u, CPUID=%08x\n",
	       limit.hi, limit.lo, tdp, signature);

	if (!grantley_cpu_pm_supported()) {
		printk(BIOS_DEBUG,
		       "Grantley: RAPL policy not implemented for CPU %08x; preserving\n",
		       signature);
		return;
	}

	if (limit.hi & PKG_POWER_LIMIT_LOCK) {
		printk(BIOS_WARNING, "Grantley: PKG_POWER_LIMIT is locked; preserving RAPL\n");
		return;
	}

	if (!(rdmsr(MSR_PLATFORM_INFO).lo & PLATFORM_INFO_TDP_PROGRAMMABLE) || !tdp) {
		printk(BIOS_WARNING,
		       "Grantley: TDP limits are not programmable (TDP raw=%u); preserving RAPL\n",
		       tdp);
		return;
	}

	/* SKU and limit share RAPL units. */
	pl1 = tdp;
	pl2 = (tdp * PKG_POWER_LIMIT_PL2_TDP_PERCENT + 50) / 100;
	if (pl2 > PKG_POWER_LIMIT_MASK)
		pl2 = PKG_POWER_LIMIT_MASK;
	if (pl2 < pl1)
		pl2 = pl1;

	expected_lo = pl1 | PKG_POWER_LIMIT_ENABLE | PKG_POWER_LIMIT_CLAMP |
		      ((PKG_POWER_LIMIT_PL1_TIME << PKG_POWER_LIMIT_TIME_SHIFT) &
		       PKG_POWER_LIMIT_TIME_BITS);
	expected_hi = pl2 | PKG_POWER_LIMIT_ENABLE | PKG_POWER_LIMIT_CLAMP |
		      ((PKG_POWER_LIMIT_PL2_TIME << PKG_POWER_LIMIT_TIME_SHIFT) &
		       PKG_POWER_LIMIT_TIME_BITS);

	limit.lo = (limit.lo & ~PKG_POWER_LIMIT_FIELD_MASK) | expected_lo;
	limit.hi = (limit.hi & ~PKG_POWER_LIMIT_FIELD_MASK) | expected_hi;
	wrmsr(MSR_PKG_POWER_LIMIT, limit);
	limit = rdmsr(MSR_PKG_POWER_LIMIT);

	if ((limit.lo & PKG_POWER_LIMIT_FIELD_MASK) != expected_lo ||
	    (limit.hi & PKG_POWER_LIMIT_FIELD_MASK) != expected_hi) {
		printk(BIOS_WARNING,
		       "Grantley: PKG_POWER_LIMIT readback=%08x:%08x, expected fields %08x:%08x\n",
		       limit.hi, limit.lo, expected_hi, expected_lo);
		return;
	}
	printk(BIOS_DEBUG,
	       "Grantley: PKG_POWER_LIMIT=%08x:%08x (PL1=%u PL2=%u raw, PL1 time=%#x PL2 time=%#x)\n",
	       limit.hi, limit.lo, pl1, pl2, PKG_POWER_LIMIT_PL1_TIME,
	       PKG_POWER_LIMIT_PL2_TIME);
}
