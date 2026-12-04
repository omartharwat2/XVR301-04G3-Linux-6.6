/* SAFE CPU-mode probe for XVR301-04G3 U-Boot. Reads CPSR/SCTLR/MIDR (all
 * readable at any PL1 in secure OR non-secure state - never faults), stores
 * them at 0x20600000, and returns to U-Boot. Load at 0x20500000; `go` to it. */
.arch armv7-a
.text
.arm
.globl _start
_start:
	movw r0, #0x0000
	movt r0, #0x2060            @ r0 = 0x20600000 (result base)
	mrs  r1, cpsr
	str  r1, [r0, #0]          @ +0x00 CPSR (bits[4:0] = mode)
	mrc  p15, 0, r2, c1, c0, 0 @ SCTLR
	str  r2, [r0, #4]          @ +0x04 SCTLR
	mrc  p15, 0, r2, c0, c0, 0 @ MIDR
	str  r2, [r0, #8]          @ +0x08 MIDR
	movw r2, #0xBEEF
	movt r2, #0xDEAD
	str  r2, [r0, #12]         @ +0x0C 0xDEADBEEF (proves the blob ran)
	bx   lr
