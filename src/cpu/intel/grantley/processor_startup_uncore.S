/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <cpu/intel/grantley/grantley_routing.h>
#include <cpu/x86/post_code.h>

.code32
.section .text

.global processor_workaround
processor_workaround:
	/* The PROCHOT workaround is specific to Haswell-EP A0. Never infer
	 * engineering-sample register compatibility from family ordering.
	 */
	pushal
	movl	$1, %eax
	cpuid
	cmpl	$CPUID_HSX_EP_A0, %eax
	jne	.Ldone_hsx_wa
	movl	$MSR_POWER_CTL, %ecx
	rdmsr
	orl	$((1 << 21) | 1), %eax
	wrmsr
.Ldone_hsx_wa:
	popal
	ret

.global qpi_pass_in_pll_ratio
qpi_pass_in_pll_ratio:
	pushal
	/* Start assuming OC feature is disabled */
	movl	$0, %edx

	/* Check actual status of OC feature */
	call	get_local_socket_id
	movl	$CSR_CAPID4_HSX_BDX, %eax
	call	read_cpu_csr
	/* OC enabled? */
	testl	$(1 << 28), %eax
	jz	.Lstore_pll_ratio

	/* This MSR is only readable if OC is enabled */
	movl	$MSR_OVER_CLOCK_PLL_RATIO, %ecx
	rdmsr
	/* PLL Ratio in Bits[1:0] */
	andl	$3, %eax
	movl	%eax, %edx

.Lstore_pll_ratio:
	/* Update scratch pad reg with PLL Ratio (EDX) */
	movl	$CSR_BIOS_NONSTICKY_SCRATCHPAD(2), %eax
	call	read_cpu_csr
	movl	%eax, %ebx

	/* QPI PLL ratio goes to bits [3:2] */
	andl	$~(3 << 2), %ebx
	shll	$2, %edx
	orl	%edx, %ebx
	movl	$CSR_BIOS_NONSTICKY_SCRATCHPAD(2), %eax
	call	write_cpu_csr

	popal
	ret

.global setup_processor_checkin_data
setup_processor_checkin_data:
	pushal

	/* ebx[31:24] = initial APIC ID, eax[3:0] = stepping */
	movl	$1, %eax
	cpuid
	andl	$0xff000000, %ebx
	shrl	$16, %ebx
	andl	$0x0f, %eax
	shll	$27, %eax
	movl	%eax, %esi
	pushl	%ebx

	/* Check if X2APIC capable */
	movl	$0, %eax
	cpuid
	popl	%ebx
	cmpl	$0x0b, %eax
	jb	.Lsave_data_and_check_in

	/* X2APIC capable, get APIC ID from cpuid leaf B */
	movl	$0x0b, %eax
	xorl	%ecx, %ecx
	cpuid
	movzwl	%dx, %ebx
	/* HW supports up to 12 bits ([31:12] = 0) */
	shll	$8, %ebx

.Lsave_data_and_check_in:
	/* ebx[23:8] = APIC ID, esi[30:27] = stepping */
	call	get_local_socket_id
	movl	$SR_PBSP_CHECKIN_CSR, %eax
	call	read_cpu_csr
	andl	$0x870000ff, %eax
	orl	%eax, %ebx
	orl	%esi, %ebx
	/* Set check in bit */
	orl	$(1 << 0), %ebx
	movl	$SR_PBSP_CHECKIN_CSR, %eax
	call	write_cpu_csr

	popal
	ret

.global post_nem_uncore_init
post_nem_uncore_init:
	pushal

	call	processor_workaround
	call	qpi_pass_in_pll_ratio
	call	setup_processor_checkin_data

	call	get_local_socket_id
	/* Get SBSP socket ID */
	movd	%xmm1, %eax
	andb	$7, %al
	/* Check if we are the SBSP */
	cmpb	%al, %cl
	jz	i_am_sbsp

	/* Push before overwriting */
	push	%ecx

	/* Clear BSP flag in MSR */
	movl	$MSR_XAPIC_BASE, %ecx
	rdmsr
	andl	$~(1 << 8), %eax
	wrmsr

	call	await_synch

i_am_sbsp:
	popal
	ret

.global get_local_socket_id
get_local_socket_id:
	/* Get socket ID from xmm2[31:24] */
	movd	%xmm2, %ecx
	shrl	$24, %ecx
	ret

.global read_cpu_csr
read_cpu_csr:
	pushl	%esi
	call	get_bus_num
	call	get_mmcfg_base
	addl	%eax, %esi
	movl	(%esi), %eax
	popl	%esi
	ret

.global write_cpu_csr
write_cpu_csr:
	pushl	%eax
	pushl	%esi
	call	get_bus_num
	call	get_mmcfg_base
	addl	%eax, %esi
	movl	%ebx, (%esi)
	popl	%esi
	popl	%eax
	ret

.global get_bus_num
get_bus_num:
	pushl	%ebx
	pushl	%ecx
	pushl	%edx

	movl	$0x0ff00000, %edx
	/* If it's socket 4 - 7, use xmm6/7 */
	cmpb	$3, %cl
	jg	is_socket4_7
	/* IIO bus numbers */
	movd	%xmm4, %ebx
	andl	%eax, %edx
	jz	1f
	/* Uncore bus numbers */
	movd	%xmm5, %ebx
	jmp	1f

is_socket4_7:
	subb	$4, %cl
	/* IIO bus numbers */
	movd	%xmm6, %ebx
	andl	%eax, %edx
	jz	1f
	/* Uncore bus numbers */
	movd	%xmm7, %ebx

1:
	shlb	$3, %cl
	shrl	%cl, %ebx
	andl	$0x000000ff, %ebx
	shll	$20, %ebx
	andl	$0x000fffff, %eax
	orl	%ebx, %eax

	popl	%edx
	popl	%ecx
	popl	%ebx
	ret

.global get_mmcfg_base
get_mmcfg_base:
	/* PCIe base address was written into the MMCFG_RULE CSR */
	movd	%xmm3, %esi
	andl	$0xfffffff0, %esi
	ret
