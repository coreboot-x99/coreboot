/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef GRANTLEY_STARTUP_MACROS
#define GRANTLEY_STARTUP_MACROS

#include <cpu/intel/grantley/grantley_routing.h>

.macro CALL_MMX3 routine_label
	movl	$.Lmmx3_ret\@, %esi
	movd	%esi, %mm3
	jmp	\routine_label
.Lmmx3_ret\@:
.endm

.macro CALL_MMX4 routine_label
	movl	$.Lmmx4_ret\@, %esi
	movd	%esi, %mm4
	jmp	\routine_label
.Lmmx4_ret\@:
.endm

.macro CALL_MMX5 routine_label
	movl	$.Lmmx5_ret\@, %esi
	movd	%esi, %mm5
	jmp	\routine_label
.Lmmx5_ret\@:
.endm

.macro CALL_MMX6 routine_label
	movl	$.Lmmx6_ret\@, %esi
	movd	%esi, %mm6
	jmp	\routine_label
.Lmmx6_ret\@:
.endm

.macro RET_ESI_MMX3
	movd	%mm3, %esi
	jmp	*%esi
.endm

.macro RET_ESI_MMX4
	movd	%mm4, %esi
	jmp	*%esi
.endm

.macro RET_ESI_MMX5
	movd	%mm5, %esi
	jmp	*%esi
.endm

.macro RET_ESI_MMX6
	movd	%mm6, %esi
	jmp	*%esi
.endm

#endif