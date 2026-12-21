/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <cpu/intel/grantley/grantley_routing.h>
#include <cpu/x86/post_code.h>

#include "early_startup.inc"

.code32
.section .text

/**********************************************************************************************/

.global early_uncore_init
early_uncore_init:
	/* Enable FXSAVE and unmasked SIMD exception support (CR4.OSFXSR |
	 * OSXMMEXCPT).  The stock SEC enables these before any IO or C code;
	 * the Uncore PEIM uses XMM registers and would fault without them. */
	movl	%cr4, %eax
	orl	$((1 << 9) | (1 << 10)), %eax
	movl	%eax, %cr4

	/* Program the early SAD I/O and MMIO target lists via CF8/CFC. */
	/* Set LOCKCONTROL.LockDisable (1:16.5:0x50 bit 0). */
	movl	$CSR_LEGACY_LOCKCONTROL, %eax
	movw	$0xcf8, %dx
	outl	%eax, %dx
	movw	$0xcfc, %dx
	inl	%dx, %eax
	orl	$1, %eax
	outl	%eax, %dx

	/* 2. Route IO Target List to Legacy Node (1:15.5:0xe0 = IOPORT_TARGET_LIST).
	 * Only offsets 0x00-0xff are reachable through CF8/CFC; the 0x7df0/0x7de0/
	 * 0x7de8 values below are devfn 0x7d (dev 15/fn 5) plus the register
	 * offset in the low byte, matching the CSR_LEGACY_*_CBO register naming. */
	movl	$CSR_LEGACY_SAD_TARGET_CBO, %eax	/* 1:15.5:0xf0 SAD_TARGET_CBO */
	movw	$0xcf8, %dx
	outl	%eax, %dx
	movw	$0xcfc, %dx
	inl	%dx, %eax
	andl	$0x38, %eax		/* keep bits 5:3 */
	shrl	$3, %eax		/* node id */
	movd	%eax, %xmm1
	movl	%eax, %ebx
	movb	$3, %cl
	movb	$7, %ch
1:
	shll	%cl, %eax
	orl	%eax, %ebx
	decb	%ch
	jnz	1b

	movl	$CSR_LEGACY_IO_TARGET_LIST_CBO, %eax	/* 1:15.5:0xe0 IOPORT_TARGET_LIST_CBO */
	movw	$0xcf8, %dx
	outl	%eax, %dx
	movw	$0xcfc, %dx
	movl	%ebx, %eax
	outl	%eax, %dx

	movl	$CSR_LEGACY_MMIO_TARGET_LIST_CBO, %eax	/* 1:15.5:0xe8 MMIO_TARGET_LIST_CBO */
	movw	$0xcf8, %dx
	outl	%eax, %dx
	movw	$0xcfc, %dx
	movl	%ebx, %eax
	outl	%eax, %dx

	/* Store CPU family/stepping in xmm1[27:8] */
	movl	$1, %eax
	cpuid
	andl	$0xfffff, %eax
	shll	$8, %eax
	movd	%xmm1, %ebx
	orl	%eax, %ebx
	movd	%ebx, %xmm1

	/* Decode 0xfc000000..0xffffffff, including CAR, as MMIO
	 * (1:15.5:0x58/0x5c = MMIO_RULE_3 base/limit). */
	movl	$(CSR_LEGACY_MMIO_RULE3_CBO + 4), %eax
	movw	$0xcf8, %dx
	outl	%eax, %dx
	movw	$0xcfc, %dx
	xorl	%eax, %eax
	outl	%eax, %dx

	movl	$CSR_LEGACY_MMIO_RULE3_CBO, %eax
	movw	$0xcf8, %dx
	outl	%eax, %dx
	movw	$0xcfc, %dx
	movl	$0xff00007f, %eax
	outl	%eax, %dx

	CALL_MMX4 enable_access_csr

	RET_ESI_MMX3

/**********************************************************************************************/

.global mid_uncore_init
mid_uncore_init:
	movl	$0x1a0, %ecx
	rdmsr
	/* If limit CPU ID is enabled (because of soft reset), disable it */
	btrl	$22, %eax
	jnc	.Lstartup_cpuid_unlimited
	wrmsr
.Lstartup_cpuid_unlimited:
	/* Set local APIC base address */
	movl	$MSR_XAPIC_BASE, %ecx
	rdmsr
	andl	$0x00000fff, %eax
	orl	$LOCAL_APIC_BASE, %eax
	andl	$~0xf, %edx
	wrmsr
	RET_ESI_MMX3

/**********************************************************************************************/

.macro pnui_vcu_wait
	movl	$VCODE_API_DELAY_COUNT, %ecx
.Lvcu_poll\@:
	movl	CSR_VCU_MAILBOX_INTERFACE(%ebp), %eax
	cmpl	$0xffffffff, %eax
	je	.Lvcu_failure
	testl	$0x80000000, %eax
	jz	.Lvcu_idle\@
	pause
	decl	%ecx
	jnz	.Lvcu_poll\@
	jmp	.Lvcu_failure
.Lvcu_idle\@:
.endm

/**********************************************************************************************/

.global pre_nem_uncore_init
pre_nem_uncore_init:
	/* Cold boot has no request for 16 KiB ECC DCU mode or enabling the
	 * debug interface. Do not access MSR 31 solely because PLATFORM_INFO
	 * advertises its capability. Sticky policy replay and the PCU A4
	 * core/ring command guarded by completed cold-reset state are not replayed
	 * here; warm entry changes only the bus routing.
	 */
	/* VCU real-hardware flag is the low byte only. Simulation has no
	 * mailbox contract. Each wait, including the initial idle wait, is
	 * bounded independently. A VCU failure is diagnostic, as in the stock
	 * cold-boot path; it must not introduce a new unconditional boot stop.
	 */
	movl	$0x300, %ecx
	rdmsr
	andl	$0xff00, %eax
	shll	$12, %eax
	orl	$GRANTLEY_ECAM_BASE, %eax
	movl	%eax, %ebp
	cmpb	$0, CSR_EMULATION_FLAG_UBOX(%ebp)
	jne	.Lpnui_exit
	pnui_vcu_wait
	/* VCU API: open sequence (IOT_LLC_SETUP) */
	movl	$0x1000a, CSR_VCU_MAILBOX_DATA(%ebp)
	movl	$0x80000002, CSR_VCU_MAILBOX_INTERFACE(%ebp)
	pnui_vcu_wait
	/* VCU API: set parameter (index = 0), required even if don't care */
	movl	$0, CSR_VCU_MAILBOX_DATA(%ebp)
	movl	$0x80000006, CSR_VCU_MAILBOX_INTERFACE(%ebp)
	pnui_vcu_wait
	/* VCU API: IOT_LLC_SETUP (index = 1) */
	movl	$0x8001100f, CSR_VCU_MAILBOX_INTERFACE(%ebp)
	pnui_vcu_wait
	/* VCU API: close sequence (IOT_LLC_SETUP) */
	movl	$0x1000a, CSR_VCU_MAILBOX_DATA(%ebp)
	movl	$0x80000003, CSR_VCU_MAILBOX_INTERFACE(%ebp)
	pnui_vcu_wait
	jmp	.Lpnui_exit

.Lvcu_failure:
	post_code(0xcb)
.Lpnui_exit:
	RET_ESI_MMX3

/**********************************************************************************************/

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

/**********************************************************************************************/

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

/**********************************************************************************************/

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

/**********************************************************************************************/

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

/**********************************************************************************************/

.global get_local_socket_id
get_local_socket_id:
	/* Get socket ID from xmm2[31:24] */
	movd	%xmm2, %ecx
	shrl	$24, %ecx
	ret

/**********************************************************************************************/

.global read_cpu_csr
read_cpu_csr:
	pushl	%esi
	call	get_bus_num
	call	get_mmcfg_base
	addl	%eax, %esi
	movl	(%esi), %eax
	popl	%esi
	ret

/**********************************************************************************************/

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

/**********************************************************************************************/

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

/**********************************************************************************************/

.global get_mmcfg_base
get_mmcfg_base:
	/* PCIe base address was written into the MMCFG_RULE CSR */
	movd	%xmm3, %esi
	andl	$0xfffffff0, %esi
	ret
