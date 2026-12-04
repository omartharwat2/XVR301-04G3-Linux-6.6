# XVR301-04G3 hardware (observed)

Sources: device boot log (`../uboot.sh`), the extracted stock device tree
(`board/xvr301-04g3/reference/stock-board.dts`), and `/proc` reads from a root
shell on the stock firmware.

- **Board**: UNIVIEW XVR301-04G3, PCB rev A. Firmware build `XVR-B3515.9.75`.
- **SoC**: SigmaStar **"Mercury6" SSC017A-S01A-S** (`compatible = "sstar,mercury6"`).
- **CPU**: 2× ARM **Cortex-A53** run in **AArch32** (stock kernel is 32-bit ARM,
  `uname` = ARMv7l). Up to 1.2 GHz; boot governor `ondemand`.
- **Interrupts**: **GICv3** @ `0x16000000` (GICD) / `0x16040000` (GICR),
  redistributor-stride 0x20000. Vendor also has `sstar,{main,pm,gpi}-intc`
  (no mainline driver — not needed for Stage 1).
- **Timer**: ARMv8 architected timer, 6 MHz (`clock-frequency = 6000000`).
- **DRAM**: 256 MiB at base **0x20000000**. Stock Linux uses ~255 MiB
  (`LX_MEM=0x1ffe0000`, trimmed by vsboard to 0xff00000) with MMA/CMA
  reservations; ~77 MiB free after the vendor stack. Our Stage-1 DT declares a
  conservative 128 MiB (bump later).
- **Console UART**: `0x1F221000`, **ns16550a-compatible, reg-shift 3**, input
  clock 172 MHz — identical IP to mainline `mstar-v7.dtsi`'s `pm_uart`. Driven
  by the stock 8250 driver; we run it **polled** (no mainline driver for the
  vendor's main-intc, and polled 8250 gives reliable TX+RX). `ttyS0`, 115200 8N1.
- **Flash**: 16 MiB **NOR** (SPI, vendor "FSP" controller — **no mainline
  driver**). MTD partitions (stock): see IMAGE_FORMAT.md. Root = squashfs on
  `/dev/mtdblock5`.
- **Filesystems the stock kernel supports**: squashfs, vfat, msdos, ntfs,
  jffs2, fuseblk (no ext4).
- **Boot chain**: IPL → U-Boot 2015.01 (2023-08-18), interactive prompt
  available. Kernel accepted by **CRC only** (no secure boot). Env:
  `kernel_addr=0xc0000 kernel_size=0x210000 loadaddr=0x20500000`.

## Not yet supported in our mainline port
NOR/SPI storage (FSP controller), Ethernet (`sstar_emac` + L3-bridge MIU flush),
USB, SATA, display/HDMI, the second CPU core (custom `mercury6_smp`), clocks
and pinctrl beyond what the UART needs. These are later stages.
