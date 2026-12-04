/* XVR301-04G3 (SigmaStar Mercury6) boot shim, prepended to the mainline zImage.
 *
 * The SoC boots the kernel in SECURE SVC (SCR.NS=0) with EL3 Monitor
 * reachable, and with the GICv3 system-register CPU interface disabled.
 * Mainline Linux's irq-gic-v3 driver assumes Non-Secure operation: it marks all
 * SPIs/PPIs as Non-Secure Group 1 and writes Non-Secure GICD_CTLR / ICC_IGRPEN1.
 * Running mainline in Secure SVC prevents Non-Secure Group 1 interrupts
 * (including the arch_timer PPI) from being delivered, hanging timers/sleep.
 *
 * This shim runs first (bootm entry), enters Monitor (EL3) via SMC, configures
 * GICv3 Distributor + CPU0 Redistributor for Non-Secure Group 1 interrupts,
 * enables ICC_MSRE / NSACR VFP access, switches SCR to Non-Secure + HCE,
 * initializes HYP system registers (HSCTLR/HCR/CNTHCTL/CNTVOFF/ICC_HSRE), and
 * returns via ERET into Non-Secure HYP mode (0x1A). It then prints CPSR and
 * ICC_HSRE over the UART and jumps to the real zImage located ZOFF bytes later.
 * Linux boot args in r0/r1/r2 are preserved untouched.
 */
.arch armv7-a
.arch_extension sec
.arch_extension virt
.text
.arm
.globl _start
.equ ZOFF, 0x400               @ zImage begins this many bytes after _start
.equ UART, 0x1f221000          @ ns16550a, reg-shift 3 -> LSR at +0x28, THR at +0

_start:
	movw	r7, #(UART & 0xffff)
	movt	r7, #(UART >> 16)      @ r7 = UART base (used by putc/puts/puthex)

	adr	r8, msg1
	bl	puts

	@ --- enter Monitor (EL3), set up GICv3 NS + HYP, return in NS-HYP ---
	mrc	p15, 0, r4, c12, c0, 1  @ save MVBAR
	adr	r5, mon_vecs
	mcr	p15, 0, r5, c12, c0, 1  @ MVBAR = our monitor vectors
	isb
	smc	#0                      @ -> smc_handler returns in Non-Secure HYP
	isb

	adr	r8, msg2
	bl	puts
	mrs	r6, cpsr                @ read CPSR (expect ...1a = HYP mode)
	bl	puthex
	adr	r8, msg3
	bl	puts
	mrc	p15, 4, r6, c12, c9, 5  @ read ICC_HSRE back
	bl	puthex
	adr	r8, msg4
	bl	puts

	@ --- enter the real kernel (zImage) in Non-Secure HYP ---
	adr	r6, _start
	add	r6, r6, #ZOFF
	bx	r6

msg1:	.asciz	"\r\n[shim] switching Secure-SVC -> Non-Secure HYP + GICv3\r\n"
msg2:	.asciz	"[shim] CPSR=0x"
msg3:	.asciz	" ICC_HSRE=0x"
msg4:	.asciz	"  -> entering Linux\r\n"
	.balign 4

@ putc: r9=char; polled THRE with timeout; clobbers r3,r10; preserves lr.
putc:
	movw	r10, #0xffff
	movt	r10, #0x000f
1:	ldrb	r3, [r7, #0x28]       @ LSR
	tst	r3, #0x20             @ THRE?
	bne	2f
	subs	r10, r10, #1
	bne	1b
	bx	lr                    @ timeout: drop char
2:	strb	r9, [r7, #0x00]       @ THR
	bx	lr

@ puts: r8=NUL-terminated string; clobbers r3,r8,r9,r10,r11.
puts:
	mov	r11, lr
1:	ldrb	r9, [r8], #1
	cmp	r9, #0
	beq	2f
	bl	putc
	b	1b
2:	bx	r11

@ puthex: print r6 as 8 hex digits; clobbers r3,r9,r10,r11,r12.
puthex:
	mov	r12, lr
	mov	r11, #28
1:	lsr	r9, r6, r11
	and	r9, r9, #0xf
	cmp	r9, #10
	addlt	r9, r9, #'0'
	addge	r9, r9, #('a' - 10)
	bl	putc
	subs	r11, r11, #4
	bge	1b
	bx	r12

	.balign 32                    @ MVBAR must be 32-byte aligned
mon_vecs:
	b	.
	b	.
	b	smc_handler
	b	.
	b	.
	b	.
	b	.
	b	.

@ Monitor mode (EL3); preserves r0, r1, r2, r7.
smc_handler:
	mcr	p15, 0, r4, c12, c0, 1  @ restore MVBAR while still in Secure EL3
	isb

	@ 0) Ensure Cortex-A53 CPUECTLR.SMPEN (bit 6) is set for SMP coherency
	mrrc	p15, 1, r5, r6, c15
	orr	r5, r5, #0x40
	mcrr	p15, 1, r5, r6, c15
	isb

	@ 1) Configure GICD (0x16000000) for Non-Secure Group 1 SPIs (SCR.NS == 0)
	movw	r5, #0x0000
	movt	r5, #0x1600
	ldr	r6, [r5, #0x00]       @ GICD_CTLR
	bic	r6, r6, #0x7          @ clear EnableGrp0 | EnableGrp1NS | EnableGrp1S
	str	r6, [r5, #0x00]
	movw	r9, #0xffff
	movt	r9, #0x000f
1:	ldr	r6, [r5, #0x00]
	tst	r6, #0x80000000       @ RWP?
	beq	2f
	subs	r9, r9, #1
	bne	1b
2:
	tst	r6, #0x40             @ GICD_CTLR.DS?
	orreq	r6, r6, #0x30         @ DS=0: ARE_S | ARE_NS
	orrne	r6, r6, #0x10         @ DS=1: ARE
	str	r6, [r5, #0x00]
	movw	r9, #0xffff
	movt	r9, #0x000f
3:	ldr	r6, [r5, #0x00]
	tst	r6, #0x80000000       @ RWP?
	beq	4f
	subs	r9, r9, #1
	bne	3b
4:
	ldr	r6, [r5, #0x04]       @ GICD_TYPER
	and	r6, r6, #0x1f         @ ITLinesNumber
	mov	r9, #1
	mvn	r10, #0               @ 0xFFFFFFFF -> Non-Secure Group 1
	mov	r11, #0
	add	r12, r5, #0x80        @ GICD_IGROUPR
	movw	r3, #0x0d00
	add	r3, r5, r3            @ GICD_IGRPMODR
5:	cmp	r9, r6
	bgt	6f
	str	r10, [r12, r9, lsl #2]
	str	r11, [r3, r9, lsl #2]
	add	r9, r9, #1
	b	5b
6:

	@ 2) Wake CPU0 GICR (0x16040000) and mark SGIs/PPIs Non-Secure Group 1
	movw	r5, #0x0000
	movt	r5, #0x1604
	ldr	r6, [r5, #0x14]       @ GICR_WAKER
	bic	r6, r6, #0x2          @ clear ProcessorSleep
	str	r6, [r5, #0x14]
	movw	r9, #0xffff
	movt	r9, #0x000f
7:	ldr	r6, [r5, #0x14]
	tst	r6, #0x4              @ ChildrenAsleep?
	beq	8f
	subs	r9, r9, #1
	bne	7b
8:
	movw	r6, #0x0000
	movt	r6, #0x1605           @ GICR SGI_base
	mvn	r10, #0
	str	r10, [r6, #0x80]      @ GICR_IGROUPR0 = 0xFFFFFFFF
	mov	r11, #0
	movw	r3, #0x0d00
	str	r11, [r6, r3]         @ GICR_IGRPMODR0 = 0
	movw	r9, #0xffff
	movt	r9, #0x000f
9:	ldr	r6, [r5, #0x00]       @ GICR_CTLR
	tst	r6, #0x8              @ RWP?
	beq	10f
	subs	r9, r9, #1
	bne	9b
10:	dsb	sy

	@ 3) Enable GICv3 SRE + Non-Secure VFP/NEON (CP10/CP11) while SCR.NS == 0
	mov	r5, #0xf
	mcr	p15, 6, r5, c12, c12, 5 @ ICC_MSRE = Enable|DIB|DFB|SRE
	mrc	p15, 0, r5, c1, c1, 2   @ NSACR
	orr	r5, r5, #0x0c00         @ allow Non-Secure CP10/CP11
	mcr	p15, 0, r5, c1, c1, 2
	isb

	@ 4) Switch SCR to Non-Secure + HCE (NS=1, HCE=1, IRQ/FIQ/EA not trapped)
	movw	r5, #0x0101
	mcr	p15, 0, r5, c1, c1, 0   @ SCR
	isb

	@ 5) Initialize Non-Secure HYP registers (SCR.NS == 1)
	mov	r5, #0
	mcr	p15, 4, r5, c1, c1, 0   @ HCR = 0
	mcr	p15, 4, r5, c1, c1, 2   @ HCPTR = 0
	mcr	p15, 4, r5, c1, c1, 3   @ HSTR = 0
	mcr	p15, 4, r5, c12, c0, 0  @ HVBAR = 0
	mrc	p15, 4, r5, c1, c0, 0   @ HSCTLR
	bic	r5, r5, #0x07           @ clear M | A | C
	bic	r5, r5, #0x1000         @ clear I
	bic	r5, r5, #0x00080000     @ clear WXN
	bic	r5, r5, #0x02000000     @ clear EE
	bic	r5, r5, #0x40000000     @ clear TE
	mcr	p15, 4, r5, c1, c0, 0   @ HSCTLR
	mov	r5, #3
	mcr	p15, 4, r5, c14, c1, 0  @ CNTHCTL = EL1PCTEN | EL1PCEN
	mov	r5, #0
	mcrr	p15, 4, r5, r5, c14     @ CNTVOFF = 0
	mov	r5, #0xf
	mcr	p15, 4, r5, c12, c9, 5  @ ICC_HSRE = Enable|DIB|DFB|SRE
	isb

	@ 6) Return into Non-Secure HYP mode (0x1A) with A/I/F masked
	mrs	r5, spsr
	bic	r5, r5, #0x3f
	orr	r5, r5, #0x1a
	orr	r5, r5, #0x1c0
	msr	spsr_cxsf, r5
	eret
