# Installing over U-Boot (`sf write`) — you run these, on the device

The host build **never** touches the device. These steps are run by you at the
U-Boot prompt over the serial console. Boot on this unit is **CRC-only** (no RSA
at boot), so no signature is involved on the `sf write`/`bootm` path.

Your env (from `uboot.sh`): `loadaddr=0x20500000`, `serverip=192.168.0.10`,
`ipaddr=192.168.0.13`, `kernel_addr=0xc0000`, `kernel_size=0x210000`,
`bootcmd=run boot_flashkernel`, and
`bootargs=console=ttyS0,115200 root=/dev/mtdblock5 rootfstype=squashfs ...`.

Flash map (contiguous, confirmed against `/proc/partitions` and `NOR_FLASH.bin`):

| region            | flash range           | size      | what            |
|-------------------|-----------------------|-----------|-----------------|
| u-boot            | 0x000000 – 0x050000   | 320 KiB   | bootloader      |
| env               | 0x050000 – 0x060000   | 64 KiB    | U-Boot env      |
| logos/config      | 0x060000 – 0x0c0000   | 384 KiB   | boot logos      |
| **kernel** (mtd4) | 0x0c0000 – 0x2d0000   | 2112 KiB  | uImage          |
| **rootfs** (mtd5) | 0x2d0000 – 0xf70000   | 12928 KiB | squashfs root   |
| tail (mtd6..10)   | 0xf70000 – 0x1000000  | 576 KiB   | activex/res/... |

---

## ============================================================
## PATH A — WORKS NOW: stock kernel + our fresh BusyBox userland
## ============================================================

This keeps the **stock vendor kernel** (byte-identical, at 0xc0000) and replaces
**only the rootfs** at 0x2d0000 with our fresh static-BusyBox squashfs
(`bin/program.img`). The stock kernel brings up the GIC/SMP/clocks/watchdog
exactly as the vendor does, then mounts our root. `bootcmd` is unchanged.

It writes **only the rootfs region**. u-boot, env and the kernel are untouched,
so recovery is just writing the stock rootfs back.

### A.0 Back up (once)
You already have `../NOR_FLASH.bin` (full 16 MiB) and `../Program.bin`, and the
build also saved the stock rootfs as `bin/program.img.stock`. Keep them.

### A.1 Put `bin/program.img` on your TFTP server
Copy `_new_sys/bin/program.img` to the TFTP root the device reaches at
`192.168.0.10` (the spaced firmware path breaks `tftpd-hpa --secure`; use a
plain dir such as `/srv/tftp` and `sudo cp _new_sys/bin/program.img /srv/tftp/`).

### A.2 Load it into RAM
```
sf probe 0
tftp ${loadaddr} program.img
```
`${filesize}` now holds the byte count (0x8e000 ≈ 581 KiB).

### A.3 Erase + write ONLY the rootfs region (kernel untouched)
```
sf erase 0x2d0000 0xca0000
sf write ${loadaddr} 0x2d0000 ${filesize}
```

### A.4 Boot — stock kernel mounts our rootfs
```
run bootcmd
```
Expected: the vendor kernel boots as always, then instead of the vendor app you
get our banner and a `xvr301:/ #` root shell on the serial console. PID1 is
busybox `init` (via `/sbin/init`), which runs `/etc/init.d/rcS` (mounts, starts
the watchdog pet) and respawns a login shell on the console.

### A.5 If the shell does not appear
- **Kernel boots but no shell / init not found:** append an explicit init and retry:
  ```
  setenv bootargs "${bootargs} init=/sbin/init"
  run boot_flashkernel
  ```
  (or `init=/bin/sh` for a bare shell, or `init=/init` for our script.)
- **Board resets every few seconds (watchdog):** our rcS starts the busybox
  watchdog daemon, but if it bites too early, boot once with `init=/bin/sh`, then
  run `watchdog -t 5 /dev/watchdog &` by hand to confirm petting works, then move
  that earlier in rcS. As a last resort disable via magic-close:
  `printf V > /dev/watchdog`.

### A.6 Recovery (restore the stock rootfs)
```
# put bin/program.img.stock on the TFTP server as program.img.stock
sf probe 0
tftp ${loadaddr} program.img.stock
sf erase 0x2d0000 0xca0000
sf write ${loadaddr} 0x2d0000 ${filesize}
run bootcmd
```
This returns the unit to the stock userland. (u-boot/env/kernel were never touched.)

---

## ============================================================
## PATH B — EXPERIMENTAL: our mainline Linux kernel (Track B)
## ============================================================

**Status: not yet booting.** The mainline kernel builds and runs up to interrupt-
controller init, then panics: your SoC's GIC-500 needs the kernel entered in
**Hyp mode**, but the vendor U-Boot hands off in SVC and has no Hyp/non-secure
switch. See `docs/BRINGUP.md`. Do **not** flash the mainline kernel over the
stock one until a RAM `bootm` reaches a shell. Test it in RAM only:

```
sf probe 0
tftp ${loadaddr} uImage.mainline
bootm ${loadaddr}
```
This loads into RAM and runs it **without** erasing flash, so a failed boot is
fixed by a power-cycle — nothing on flash changed. Paste the log back.

Once (if) it reaches a shell in RAM, only then flash it to the kernel region:
```
sf erase 0xc0000 0x210000
sf write ${loadaddr} 0xc0000 ${filesize}
run boot_flashkernel
```
Recovery for the kernel region (restore stock kernel):
```
# put bin/uImage.stock on the TFTP server
tftp ${loadaddr} uImage.stock
sf erase 0xc0000 0x210000
sf write ${loadaddr} 0xc0000 ${filesize}
run boot_flashkernel
```
