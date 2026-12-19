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
	pusha
	movl	$1, %eax
	cpuid
	cmpl	$CPUID_HSX_EP_A0, %eax
	jne	.Ldone_hsx_wa
	movl	$MSR_POWER_CTL, %ecx
	rdmsr
	orl	$((1 << 21) | 1), %eax
	wrmsr
.Ldone_hsx_wa:
	popa
	ret

#define MSR_OVER_CLOCK_PLL_RATIO 0x61e

.global setup_processor_checkin_data
setup_processor_checkin_data:
	/* Publish the package BSP ABI consumed by Uncore: check-in bit 0,
	 * OC PLL ratio [3:2], initial APIC ID [23:8], stepping [30:27].
	 * All other scratch fields survive. No OC-capability means MSR 61e
	 * is not readable, not merely that its result should be ignored.
	 */
	pusha

	movl	$0x300, %ecx
	rdmsr
	andl	$0xff00, %eax
	shll	$12, %eax
	orl	$GRANTLEY_ECAM_BASE, %eax
	movl	%eax, %ebp

	movl	$1, %eax
	cpuid
	andl	$15, %eax
	shll	$27, %eax
	movl	%eax, %esi
	shrl	$24, %ebx
	shll	$8, %ebx
	movl	%ebx, %edi
	xorl	%eax, %eax
	cpuid
	cmpl	$0xb, %eax
	jb	.Lstartup_apic_id_ready
	movl	$0xb, %eax
	xorl	%ecx, %ecx
	cpuid
	testl	%ebx, %ebx
	jz	.Lstartup_apic_id_ready
	movzwl	%dx, %edi
	shll	$8, %edi
.Lstartup_apic_id_ready:
	orl	%edi, %esi
	/* Get QPI PLL ratio */
	xorl	%edi, %edi
	movl	CSR_CAPID4_HSX_BDX(%ebp), %eax
	cmpl	$0xffffffff, %eax
	je	.Lstartup_post_failure
	testl	$(1 << 28), %eax
	jz	.Lqpi_pll_oc_disabled
	movl	$0x61e, %ecx
	rdmsr
	andl	$3, %eax
	shll	$2, %eax
	movl	%eax, %edi
.Lqpi_pll_oc_disabled:
	movl	CSR_BIOS_NONSTICKY_SCRATCHPAD(2)(%ebp), %eax
	andl	$0x870000f3, %eax
	orl	%esi, %eax
	orl	%edi, %eax
	orl	$1, %eax
	movl	%eax, CSR_BIOS_NONSTICKY_SCRATCHPAD(2)(%ebp)
	cmpl	CSR_BIOS_NONSTICKY_SCRATCHPAD(2)(%ebp), %eax
	jne	.Lstartup_post_failure
	jmp	.Lstartup_post_ready
.Lstartup_post_failure:
	post_code(0xcc)
	cli
.Lstartup_post_halt:
	hlt
	jmp	.Lstartup_post_halt
.Lstartup_post_ready:
	popa
	ret

.global post_nem_uncore_init
post_nem_uncore_init:
	pusha

	call processor_workaround
	call setup_processor_checkin_data

	/* Get local socket ID */
	movd	%xmm2, %ecx
	shrl	$24, %ecx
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
	popa
	ret
