/* GICv3 SRE enabler for XVR301-04G3 (SigmaStar Mercury6), Secure-SVC boot.
 *
 * The vendor U-Boot hands off in SECURE PL1 (SCR.NS=0) but EL3 left the GIC
 * system-register interface disabled (ICC_SRE.SRE reads back 0 -> "disabled").
 * GIC-500 has no memory-mapped CPU interface, so Linux's GICv3 driver panics.
 *
 * This blob, run via `go`, installs a temporary Monitor vector, SMCs into
 * Monitor (EL3), sets ICC_MSRE = Enable|DIB|DFB|SRE, returns to Secure SVC,
 * sets ICC_SRE = DIB|DFB|SRE, restores MVBAR, and returns to U-Boot. The
 * ICC_MSRE state persists across `bootm`, so the mainline kernel's GIC init
 * then succeeds. Result at 0x20600020: ICC_SRE readback (expect 0x7) + marker.
 *
 * CP15 GICv3 regs (per Linux arch/arm/include/asm/arch_gicv3.h):
 *   ICC_SRE  = p15,0,c12,c12,5     ICC_MSRE = p15,6,c12,c12,5
 */
.arch armv7-a
.arch_extension sec
.text
.arm
.globl _start
_start:
	mrc	p15, 0, r4, c12, c0, 1	@ r4 = saved MVBAR
	adr	r0, mon_vectors
	mcr	p15, 0, r0, c12, c0, 1	@ MVBAR = our monitor vectors
	isb
	smc	#0			@ -> Monitor (sets ICC_MSRE), returns here
	isb
	mcr	p15, 0, r4, c12, c0, 1	@ restore MVBAR
	isb
	mov	r0, #0x7		@ ICC_SRE = SRE|DFB|DIB
	mcr	p15, 0, r0, c12, c12, 5
	isb
	movw	r0, #0x0020
	movt	r0, #0x2060		@ r0 = 0x20600020
	mrc	p15, 0, r1, c12, c12, 5	@ read ICC_SRE back
	str	r1, [r0, #0]		@ +0x20 ICC_SRE (expect 0x00000007)
	movw	r1, #0x5EE0
	movt	r1, #0x600D
	str	r1, [r0, #4]		@ +0x24 marker 0x600D5EE0 (ran OK)
	bx	lr

	.balign 32			@ MVBAR must be 32-byte aligned
mon_vectors:
	b	.			@ +0x00 reset
	b	.			@ +0x04 undef
	b	smc_handler		@ +0x08 SMC
	b	.			@ +0x0C prefetch abort
	b	.			@ +0x10 data abort
	b	.			@ +0x14 reserved
	b	.			@ +0x18 IRQ
	b	.			@ +0x1C FIQ
smc_handler:				@ Monitor mode (EL3)
	mov	r0, #0xF		@ ICC_MSRE = Enable|DIB|DFB|SRE
	mcr	p15, 6, r0, c12, c12, 5
	isb
	movs	pc, lr			@ return to Secure SVC (SPSR_mon -> CPSR)
