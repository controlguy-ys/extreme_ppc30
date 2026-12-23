/*
 * PPC30-BareOS v1.0 - ARMv7-A exception vectors and startup stub.
 * MIT License. Entered at PA 0x8E000000 with MMU/caches off, IRQ/FIQ masked,
 * and r0 pointing to bare_boot_info_t at PA 0x8E0FF000.
 */
	.syntax unified
	.cpu cortex-a8
	.fpu neon
	.arm

	.section .text.vectors, "ax"
	.align 5
	.global _vectors
_vectors:
	b	_start
	b	_exc_undef
	b	_exc_svc
	b	_exc_pabt
	b	_exc_dabt
	b	_exc_rsvd
	b	_irq_handler
	b	_exc_fiq

	.section .text, "ax"
	.align 4
	.global _start
_start:
	mov	r4, r0

	/* Mask IRQ/FIQ/async abort */
	cpsid	aif

	/* Breadcrumb 0xB4AE0002: entered _start at PA 0x8E000020 */
	ldr	r0, =0x44E3E06C
	ldr	r1, =0x83E70B13
	str	r1, [r0]
	ldr	r1, =0x95A4F1E0
	str	r1, [r0, #4]
	ldr	r1, =0xB4AE0002
	str	r1, [r0, #-12]
	dsb

	/* Set up IRQ mode stack */
	cps	#0x12
	ldr	sp, =0x8E0FC000

	/* Switch back to SVC mode and set up SVC stack */
	cps	#0x13
	ldr	sp, =0x8E0FE000

	/* Zero BSS section */
	ldr	r0, =__bss_start
	ldr	r1, =__bss_end
	mov	r2, #0
1:
	cmp	r0, r1
	strlo	r2, [r0], #4
	blo	1b

	/* Install VBAR = 0x8E000000 and force low vectors (SCTLR.V = 0) */
	ldr	r0, =_vectors
	mcr	p15, 0, r0, c12, c0, 0
	mrc	p15, 0, r0, c1, c0, 0
	bic	r0, r0, #(1 << 13)
	mcr	p15, 0, r0, c1, c0, 0
	dsb
	isb

	/* Enable CP10/CP11 full access and turn on VFPv3/NEON */
	mrc	p15, 0, r0, c1, c0, 2
	orr	r0, r0, #0x00F00000
	mcr	p15, 0, r0, c1, c0, 2
	isb
	mov	r0, #0x40000000
	vmsr	fpexc, r0
	isb

	/* Enter C kernel: bare_main(boot_info_pa) */
	mov	r0, r4
	bl	bare_main

	/* Fallback global warm reset via AM335x PRM_RSTCTRL */
_warm_reset_fallback:
	ldr	r0, =0x44E00F00
	mov	r1, #1
	str	r1, [r0]
	dsb
	isb
2:
	wfi
	b	2b

	.align 4
_irq_handler:
	sub	lr, lr, #4
	stmfd	sp!, {r0-r3, r12, lr}
	bl	bare_irq_dispatch
	ldmfd	sp!, {r0-r3, r12, pc}^

	.align 4
_exc_undef:
	mov	r0, #1
	mov	r1, lr
	b	_fault_entry

_exc_svc:
	mov	r0, #2
	mov	r1, lr
	b	_fault_entry

_exc_pabt:
	mov	r0, #3
	mov	r1, lr
	b	_fault_entry

_exc_dabt:
	mov	r0, #4
	mov	r1, lr
	b	_fault_entry

_exc_rsvd:
	mov	r0, #5
	mov	r1, lr
	b	_fault_entry

_exc_fiq:
	mov	r0, #6
	mov	r1, lr
	b	_fault_entry

_fault_entry:
	cpsid	aif
	ldr	sp, =0x8E0FE000
	bl	bare_fault_reboot
	b	_warm_reset_fallback

	.global bare_burst_copy64
	.type bare_burst_copy64, %function
	.align 4
bare_burst_copy64:
	/* r0 = dst, r1 = src, r2 = n_bytes (multiple of 64) */
	cmp	r2, #64
	bxlo	lr
3:
	pld	[r1, #64]
	vldmia	r1!, {d0-d7}
	vstmia	r0!, {d0-d7}
	subs	r2, r2, #64
	bhi	3b
	bx	lr
