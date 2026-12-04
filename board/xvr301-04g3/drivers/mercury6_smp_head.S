/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Secondary CPU (CPU1) entry trampoline for SigmaStar Mercury6 (Cortex-A53).
 *
 * When CPU0 unlocks CPU1 via smpctrl (0x1f204058 = 0xbabe), CPU1 exits the
 * vendor BootROM holding pen in Secure SVC (SCR.NS=0) with MMU/caches off,
 * CPUECTLR.SMPEN=0, EL3 Monitor reachable, and CPU1's GICv3 redistributor
 * (0x16060000) asleep with SGIs/PPIs left in Secure Group 0.
 *
 * Mainline Linux on Mercury6 boots in Non-Secure HYP (0x1a) via boot-shim.S.
 * Before jumping to secondary_startup_arm, CPU1 must therefore drop through
 * Monitor (EL3) to enable CPUECTLR.SMPEN, wake GICR1, mark CPU1 SGIs/PPIs
 * Non-Secure Group 1, enable ICC_MSRE/NSACR/ICC_HSRE, and ERET to NS-HYP.
 */
#include <linux/linkage.h>
#include <asm/assembler.h>

	.arch armv7-a
	.arch_extension sec
	.arch_extension virt
	.text
	.arm

ENTRY(sstar_mercury6_secondary_startup)
	cpsid	aif

	mrs	r0, cpsr
	and	r0, r0, #0x1f
	cmp	r0, #0x1a		@ already in Non-Secure HYP?
	beq	2f

	/* Enter Monitor (EL3) via temporary per-CPU MVBAR */
	mrc	p15, 0, r4, c12, c0, 1	@ save MVBAR
	adr	r5, mercury6_sec_mon_vecs
	mcr	p15, 0, r5, c12, c0, 1
	isb
	smc	#0
	isb

2:
	/* PC-relative jump to physical address of secondary_startup_arm */
	adr	r0, 3f
	ldr	r1, [r0]
	add	r0, r0, r1
	bx	r0

	.balign 4
3:	.long	secondary_startup_arm - .

	.balign 32
mercury6_sec_mon_vecs:
	b	.
	b	.
	b	mercury6_sec_smc_handler
	b	.
	b	.
	b	.
	b	.
	b	.

mercury6_sec_smc_handler:
	/* Restore original MVBAR while still in Secure EL3 */
	mcr	p15, 0, r4, c12, c0, 1
	isb

	/* 1) Enable Cortex-A53 CPUECTLR.SMPEN (bit 6) for L1/L2 coherency */
	mrrc	p15, 1, r5, r6, c15
	orr	r5, r5, #0x40
	mcrr	p15, 1, r5, r6, c15
	isb

	/* 2) Wake CPU1 GICR (0x16060000) & mark SGIs/PPIs Non-Secure Group 1 */
	movw	r5, #0x0000
	movt	r5, #0x1606		@ CPU1 GICR RD_base
	ldr	r6, [r5, #0x14]		@ GICR_WAKER
	bic	r6, r6, #0x2		@ clear ProcessorSleep
	str	r6, [r5, #0x14]
	movw	r9, #0xffff
	movt	r9, #0x000f
10:	ldr	r6, [r5, #0x14]
	tst	r6, #0x4		@ ChildrenAsleep?
	beq	11f
	subs	r9, r9, #1
	bne	10b
11:
	movw	r6, #0x0000
	movt	r6, #0x1607		@ CPU1 GICR SGI_base
	mvn	r10, #0
	str	r10, [r6, #0x80]	@ GICR_IGROUPR0 = 0xFFFFFFFF
	mov	r11, #0
	movw	r3, #0x0d00
	str	r11, [r6, r3]		@ GICR_IGRPMODR0 = 0
	movw	r9, #0xffff
	movt	r9, #0x000f
12:	ldr	r6, [r5, #0x00]		@ GICR_CTLR
	tst	r6, #0x8		@ RWP?
	beq	13f
	subs	r9, r9, #1
	bne	12b
13:	dsb	sy

	/* 3) Enable GICv3 SRE + Non-Secure VFP/NEON while SCR.NS == 0 */
	mov	r5, #0xf
	mcr	p15, 6, r5, c12, c12, 5	@ ICC_MSRE = Enable|DIB|DFB|SRE
	mrc	p15, 0, r5, c1, c1, 2	@ NSACR
	orr	r5, r5, #0x0c00		@ allow Non-Secure CP10/CP11
	mcr	p15, 0, r5, c1, c1, 2
	isb

	/* 4) Switch SCR to Non-Secure + HCE */
	movw	r5, #0x0101
	mcr	p15, 0, r5, c1, c1, 0	@ SCR
	isb

	/* 5) Initialize Non-Secure HYP registers */
	mov	r5, #0
	mcr	p15, 4, r5, c1, c1, 0	@ HCR = 0
	mcr	p15, 4, r5, c1, c1, 2	@ HCPTR = 0
	mcr	p15, 4, r5, c1, c1, 3	@ HSTR = 0
	mcr	p15, 4, r5, c12, c0, 0	@ HVBAR = 0
	mrc	p15, 4, r5, c1, c0, 0	@ HSCTLR
	bic	r5, r5, #0x07		@ clear M | A | C
	bic	r5, r5, #0x1000		@ clear I
	bic	r5, r5, #0x00080000	@ clear WXN
	bic	r5, r5, #0x02000000	@ clear EE
	bic	r5, r5, #0x40000000	@ clear TE
	mcr	p15, 4, r5, c1, c0, 0	@ HSCTLR
	mov	r5, #3
	mcr	p15, 4, r5, c14, c1, 0	@ CNTHCTL = EL1PCTEN | EL1PCEN
	mov	r5, #0
	mcrr	p15, 4, r5, r5, c14	@ CNTVOFF = 0
	mov	r5, #0xf
	mcr	p15, 4, r5, c12, c9, 5	@ ICC_HSRE = Enable|DIB|DFB|SRE
	isb

	/* 6) Return into Non-Secure HYP mode (0x1A) with A/I/F masked */
	mrs	r5, spsr
	bic	r5, r5, #0x3f
	orr	r5, r5, #0x1a
	orr	r5, r5, #0x1c0
	msr	spsr_cxsf, r5
	eret
ENDPROC(sstar_mercury6_secondary_startup)

