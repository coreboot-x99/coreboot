/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <cpu/intel/grantley/grantley_routing.h>
#include <cpu/x86/post_code.h>

.code32
.section .text

#define TXT_PUBLIC_BASE		0xfed30000
#define TPM_STATUS_REG_ADDR	0xfed40000
#define MSR_LT_UNLOCK_MEMORY	0x2e6

.global txt_init
txt_init:
	/* TXT memory unlock is permitted only with SMX and this package's
	 * TXT status bit asserted. An absent MMIO register is not permission.
	 * The TPM status read must precede the memory-unlock MSR write.
	 */
	/* Check LTSX support */
	movl	$1, %eax
	cpuid
	testl	$(1 << 6), %ecx
	jz	.Ltxt_init_exit
	movl	(TXT_PUBLIC_BASE + 0x10), %eax
	cmpl	$0xffffffff, %eax
	je	.Ltxt_init_exit
	testl	$1, %eax
	jz	.Ltxt_init_exit
	movl	TPM_STATUS_REG_ADDR, %eax
	movl	$MSR_LT_UNLOCK_MEMORY, %ecx
	xorl	%eax, %eax
	xorl	%edx, %edx
	wrmsr
.Ltxt_init_exit:
	ret
