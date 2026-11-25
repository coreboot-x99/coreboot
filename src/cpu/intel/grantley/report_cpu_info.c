/* SPDX-License-Identifier: GPL-2.0-only */

#include <console/console.h>
#include <cpu/cpu.h>
#include <cpu/intel/grantley/grantley.h>
#include <cpu/intel/grantley/grantley_routing.h>
#include <cpu/intel/microcode.h>
#include <cpu/x86/msr.h>
#include <device/pci_ops.h>
#include <string.h>
#include <types.h>

static const char *get_cpu_type(const u32 cpu_id)
{
	const u8 bus = grantley_uncore_bus();
	const pci_devfn_t pcu_fun3 = PCI_DEV(bus, 30, 3);

	const uint32_t capid1 = pci_s_read_config32(pcu_fun3, 0x88);
	const uint32_t capid4 = pci_s_read_config32(pcu_fun3, 0x94);

	const u32 hsx_type = capid4 & (BIT(29) | BIT(7) | BIT(6));
	const u32 bdx_type = capid1 & BIT(20);

	switch (cpu_id) {
	case CPUID_HSX_EP_A0:
		return "Haswell-EP A0";
	case CPUID_HSX_EP_B0:
		return "Haswell-EP B0";
	case CPUID_HSX_EP_C0:
		if (hsx_type == (BIT(29) | BIT(7)))
			return "Haswell-EP C1";
		else if (hsx_type == (BIT(29) | BIT(6)))
			return "Haswell-EP M1";
		else
			return "Haswell-EP C0";
	case CPUID_BDX_EP_A0:
		if (bdx_type)
			return "Broadwell-EP A1";
		else
			return "Broadwell-EP A0";
	case CPUID_BDX_EP_B0:
		return "Broadwell-EP B0";
	case CPUID_BDX_DE_T0:
		return "Broadwell-DE T0";
	case CPUID_BDX_DE_U0:
		return "Broadwell-DE U0";
	case CPUID_BDX_DE_V0:
		if (bdx_type)
			return "Broadwell-DE V1";
		else
			return "Broadwell-DE V0";
	default:
		return "Unknown";
	}
}

void report_cpu_info(void)
{
	static const char *const mode[] = {"NOT ", ""};

	char cpu_string[50];
	char *cpu_name = cpu_string; /* 48 bytes are reported */

	const u32 index = 0x80000000;
	struct cpuid_result cpuidr = cpuid(index);
	if (cpuidr.eax < 0x80000004) {
		strcpy(cpu_string, "Platform info not available");
	} else {
		u32 *p = (u32 *)cpu_string;
		for (unsigned int i = 2; i <= 4; i++) {
			cpuidr = cpuid(index + i);
			*p++ = cpuidr.eax;
			*p++ = cpuidr.ebx;
			*p++ = cpuidr.ecx;
			*p++ = cpuidr.edx;
		}
	}
	/* Skip leading spaces in CPU name string */
	while (cpu_name[0] == ' ')
		cpu_name++;

	const u32 cpu_id = cpu_get_cpuid();
	const char *cpu_type = get_cpu_type(cpu_id);

	printk(BIOS_DEBUG, "CPU: %s\n", cpu_name);
	printk(BIOS_DEBUG, "CPU: ID %x, %s, ucode: %08x\n",
	       cpu_id, cpu_type, get_current_microcode_rev());

	const u32 cpu_feature_flag = cpu_get_feature_flags_ecx();
	const bool aes = (cpu_feature_flag & CPUID_AES);
	const bool txt = (cpu_feature_flag & CPUID_SMX);
	const bool vt  = (cpu_feature_flag & CPUID_VMX);
	printk(BIOS_DEBUG, "CPU: AES %ssupported, TXT %ssupported, VT %ssupported\n",
	       mode[aes], mode[txt], mode[vt]);
}
