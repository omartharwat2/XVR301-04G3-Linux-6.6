/* DIAGNOSTIC secure-state probe. Reads SCR (CP15 c1,c1,0) which is accessible
 * ONLY in secure PL1. If secure: SCR stored at 0x20600010 + marker 0x5EC0600D
 * at 0x20600014. If NON-secure: the MRC is UNDEFINED -> U-Boot prints an
 * "undefined instruction" dump and the marker is NOT written. Either outcome
 * answers the question. Load at 0x20500000; `go` to it; power-cycle after. */
.arch armv7-a
.text
.arm
.globl _start
_start:
	movw r0, #0x0010
	movt r0, #0x2060            @ r0 = 0x20600010
	mov  r3, #0
	str  r3, [r0, #4]          @ clear marker first
	mrc  p15, 0, r2, c1, c1, 0 @ SCR  (UNDEF if non-secure PL1)
	str  r2, [r0, #0]          @ +0x10 SCR (secure only)
	movw r2, #0x600D
	movt r2, #0x5EC0
	str  r2, [r0, #4]          @ +0x14 0x5EC0600D (reached only if secure)
	bx   lr
