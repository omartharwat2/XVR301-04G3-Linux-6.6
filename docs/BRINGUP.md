# Staged mainline bring-up

Each stage is validated on the device over UART (you run it, paste the log back).
"Done" means observed on hardware, not merely compiled.

## Stage 1 — boot to a UART shell  (THIS BUILD)
- Mainline Linux 6.6.163, `ARCH=arm` (AArch32 on the A53 cores).
- Machine match: one-line patch adds `"sstar,mercury6"` to mach-mstar's
  `mstarv7_board_dt_compat[]` (`board/.../0001-*.patch`). `mstarv7_init` only
  optionally maps `mstar,l3bridge`; absent = harmless warning.
- Console: `ns16550a` @0x1f221000, reg-shift 3, clk 172 MHz, **polled** 8250 +
  `earlycon` via `stdout-path`.
- Interrupts: GICv3 from the stock DTS; **single core** (`maxcpus=1`, SMP off).
- Rootfs: static musl BusyBox **initramfs embedded in the kernel** — needs no
  NOR/clock/pinctrl driver to reach a shell.
- Install: `sf write` the uImage to 0xc0000 (docs/FLASHING.md). RAM-boot first.
- **Expected milestone**: `earlycon` prints, mainline banner, `xvr301:/ #` shell.

### If Stage 1 shows nothing / garbage / hangs
- **No output at all**: GICv3 or timer PPIs wrong -> kernel can't get a tick.
  Re-check the GIC reg in the DTS against `stock-board.dts`; confirm `earlycon`
  is on the cmdline. Garbled chars = wrong UART baud divisor -> adjust the DT
  `clock-frequency` (try the stock UART clock; 172 MHz is the infinity value).
- **Prints then stops after "Uncompressing"**: zImage load/reloc issue -> verify
  the uImage load/entry is 0x20008000 and the appended DTB is intact.
- **Resets after a few seconds**: a hardware watchdog armed by IPL/u-boot. Stage 1
  enables no wdt driver; if this happens we add the SigmaStar wdt node/driver and
  pet it. `/init` already tries the magic-close disable if `/dev/watchdog` exists.

## Stage 2 — SMP + SigmaStar interrupt controller
Bring up CPU1 (custom `mercury6_smp`, not the mstar `smpctrl` magic) and the
`sstar,{main,pm,gpi}-intc` tree. Needs an out-of-tree SMP/irq port.

## Stage 3 — storage + NOR root
Port a SigmaStar **FSP SPI-NOR** controller driver (none upstream) + clock/pinctrl
so MTD exposes the partitions and root can be a **squashfs on /dev/mtdblock5**
(XZ, 1 MiB block, like stock). Then `program.img` becomes a real component again
and the full flash layout is used. Largest unknown; no upstream base.

## Later
Ethernet (`sstar_emac` + L3-bridge MIU flush barrier), USB, SATA, display/HDMI.

---

# Track B blocker: GICv3 needs Hyp-mode entry (as of 2026-12-03)

The mainline kernel boots to interrupt-controller init and then panics:
`GICv3: GIC: unable to set SRE (disabled at EL2), panic ahead`.

Chain of facts:
- The stock DTS declares `compatible = "arm,gic-v3"` (GIC-500). A GICv3 CPU
  interface is reached only through CP15 system registers, enabled via `ICC_SRE`.
  There is **no** memory-mapped GICv2 CPU interface to fall back to.
- Enabling `ICC_SRE` from non-secure PL1 (SVC) requires EL2 (Hyp) to have set
  `ICC_HSRE.Enable`. The kernel reports it is "disabled at EL2".
- The kernel prints "CPU: All CPU(s) started in SVC mode." -> U-Boot handed off
  in SVC, not Hyp.
- The vendor U-Boot binary has **no** non-secure/virt/PSCI/`bootm_boot_mode`
  code (checked the strings), so `setenv bootm_boot_mode hyp` is a no-op, and
  there is no U-Boot source to rebuild.

So the fix needs the kernel entered in Hyp, OR `ICC_SRE` enabled by secure
firmware. Which is possible depends on the security state U-Boot runs in:
- **Secure SVC with EL3/Monitor reachable** -> a small trampoline can enter
  Monitor (SMC), enable SRE (`ICC_MSRE`) or switch to non-secure Hyp, then boot
  the kernel. Mainline becomes feasible with no change to flashed U-Boot.
- **Non-secure SVC under a locked EL2** -> EL3/EL2 are not reachable from our
  code; mainline needs a rebuilt/augmented U-Boot (out of scope without source).

## The deciding probe (you run it; nothing is flashed)

Two tiny position-independent blobs run via `go` and write results to
0x20600000. Load at `${loadaddr}` (0x20500000). Disable caches first so the
freshly-written code is fetched coherently.

### Probe 1 - CPU mode (SAFE, always returns cleanly)
`bin/modeprobe.bin` reads CPSR/SCTLR/MIDR (readable in any PL1) and stores:
  +0x00 CPSR   +0x04 SCTLR   +0x08 MIDR   +0x0C 0xDEADBEEF (ran-OK marker)

```
icache off
dcache off
tftp ${loadaddr} modeprobe.bin        # or poke the 12 words with mw.l (see below)
go ${loadaddr}
md.l 0x20600000 4
```
Read the result:
- word[3] must be `deadbeef` (else caches/relocation issue - retry).
- word[0] bits[4:0] = mode: **0x13 = SVC** (expected), 0x1a = Hyp, 0x16 = Monitor.
- word[2] MIDR confirms Cortex-A53.

### Probe 2 - secure vs non-secure (DIAGNOSTIC, may dump + power-cycle)
`bin/scrprobe.bin` reads `SCR` (secure-PL1 only):
  +0x10 SCR   +0x14 0x5EC0600D (written only if secure)
```
icache off
dcache off
tftp ${loadaddr} scrprobe.bin
go ${loadaddr}
md.l 0x20600010 2
```
- If `md.l` shows marker `5ec0600d` at +0x14 -> **secure PL1**; SCR is at +0x10
  (NS bit0 = 0). Trampoline path is feasible - send me the SCR value.
- If U-Boot prints "undefined instruction" (or the marker stays 0) -> **non-secure
  PL1**. Mainline is blocked without a rebuilt U-Boot; stay on the Track A system.
  Power-cycle to recover (nothing was flashed).

### No-TFTP fallback for Probe 1 (poke the words, then go)
```
icache off
dcache off
mw.l 0x20500000 0xe3000000; mw.l 0x20500004 0xe3420060
mw.l 0x20500008 0xe10f1000; mw.l 0x2050000c 0xe5801000
mw.l 0x20500010 0xee112f10; mw.l 0x20500014 0xe5802004
mw.l 0x20500018 0xee102f10; mw.l 0x2050001c 0xe5802008
mw.l 0x20500020 0xe30b2eef; mw.l 0x20500024 0xe34d2ead
mw.l 0x20500028 0xe580200c; mw.l 0x2050002c 0xe12fff1e
go 0x20500000
md.l 0x20600000 4
```
