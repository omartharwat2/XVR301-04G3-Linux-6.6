#!/usr/bin/env python3
"""
End-to-end build for the XVR301-04G3 (SigmaStar Mercury6) mainline Stage-1 image.

Pipeline:
  sources -> static BusyBox -> initramfs list -> mainline zImage (+appended DTB)
          -> legacy uImage (0x20008000) -> GNVR Program.bin -> bin/ + manifest

IMPORTANT: the firmware directory name contains a space, which the kernel/busybox
Kbuild cannot handle. All heavy trees (toolchain copy, kernel/busybox source and
object trees) therefore live under a space-free BUILD_ROOT; only the final
artifacts are copied back into _new_sys/bin/. Override with env M6_BUILD_ROOT.
"""
import os, sys, shutil, subprocess, hashlib, json, time

HERE      = os.path.dirname(os.path.abspath(__file__))
NEW_SYS   = os.path.dirname(HERE)
FW_DIR    = os.path.dirname(NEW_SYS)                     # holds Program.bin, u-boot.bin, NOR_FLASH.bin
BUILD_ROOT= os.environ.get("M6_BUILD_ROOT",
                           os.path.join(os.path.dirname(FW_DIR), "m6-build"))

LINUX_VER   = "6.6.163"
BUSYBOX_VER = "1.38.0"
TC_NAME     = "armv7-eabihf--musl--stable-2020.08-1"
TC_SRC      = os.path.join(FW_DIR, "mercury6-linux", "toolchain", TC_NAME)

# Flash / image constants (see docs/IMAGE_FORMAT.md, docs/HARDWARE.md)
KERNEL_LOAD = 0x20008000

def sh(cmd, cwd=None, env=None):
    print("  $", " ".join(cmd) if isinstance(cmd, list) else cmd)
    subprocess.run(cmd, cwd=cwd, env=env, check=True,
                   shell=isinstance(cmd, str))

def need_space_free(p, what):
    if " " in p:
        sys.exit(f"ERROR: {what} path contains a space: {p!r}\n"
                 f"Set M6_BUILD_ROOT to a space-free location.")

def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()

def main():
    t0 = time.time()
    need_space_free(BUILD_ROOT, "BUILD_ROOT")
    src  = os.path.join(BUILD_ROOT, "src")
    obj  = os.path.join(BUILD_ROOT, "obj")
    tc   = os.path.join(BUILD_ROOT, "tc")
    for d in (src, obj, os.path.join(NEW_SYS, "bin")):
        os.makedirs(d, exist_ok=True)
    cross = os.path.join(tc, "bin", "arm-linux-")

    # 0) toolchain at a space-free path
    if not os.path.exists(os.path.join(tc, "bin", "arm-linux-gcc")):
        print("[0] copying toolchain to space-free path")
        if not os.path.isdir(TC_SRC):
            sys.exit(f"toolchain not found at {TC_SRC}")
        shutil.copytree(TC_SRC, tc, symlinks=True)

    # 1) sources
    print("[1] fetch + extract sources")
    sh([sys.executable, "-I", os.path.join(HERE, "fetch_sources.py"),
        "--downloads", os.path.join(NEW_SYS, "downloads"), "--src", src])
    kdir = os.path.join(src, f"linux-{LINUX_VER}")
    bdir = os.path.join(src, f"busybox-{BUSYBOX_VER}")

    # 1b) apply kernel machine-match patch + out-of-tree XVR301-04G3 drivers (idempotent)
    mstarv7 = os.path.join(kdir, "arch/arm/mach-mstar/mstarv7.c")
    txt = open(mstarv7).read()
    if '"sstar,mercury6"' not in txt:
        print("[1b] patching mach-mstar to claim sstar,mercury6")
        txt = txt.replace('\t"mstar,mercury5",\n',
                          '\t"mstar,mercury5",\n\t"sstar,mercury6",\n')
        open(mstarv7, "w").write(txt)

    drv_src = os.path.join(NEW_SYS, "board/xvr301-04g3/drivers")
    driver_files = [
        ("ahci_sstar_mercury6.c", "drivers/ata/ahci_sstar_mercury6.c"),
        ("spi-sstar-fsp.c", "drivers/spi/spi-sstar-fsp.c"),
        ("gpio-sstar-mercury6.c", "drivers/gpio/gpio-sstar-mercury6.c"),
        ("ehci-sstar-mercury6.c", "drivers/usb/host/ehci-sstar-mercury6.c"),
        ("sstar_emac.c", "drivers/net/ethernet/sstar_emac.c"),
        ("mercury6_smp_head.S", "arch/arm/mach-mstar/mercury6_smp_head.S"),
    ]
    for sname, drel in driver_files:
        shutil.copy2(os.path.join(drv_src, sname), os.path.join(kdir, drel))

    def patch_once(relpath, marker, old, new):
        p = os.path.join(kdir, relpath)
        t = open(p).read()
        if marker not in t:
            if old not in t:
                sys.exit(f"ERROR: anchor {old!r} not found in {relpath}")
            t = t.replace(old, new, 1)
            open(p, "w").write(t)

    # SATA AHCI
    patch_once(
        "drivers/ata/Kconfig",
        "config AHCI_SSTAR_MERCURY6",
        "endif # ATA_SFF\nendif # ATA",
        "endif # ATA_SFF\n\nconfig AHCI_SSTAR_MERCURY6\n"
        '\ttristate "SigmaStar Mercury6 SATA AHCI support"\n'
        "\tdepends on OF\n"
        "\tselect SATA_HOST\n"
        "\thelp\n"
        "\t  AHCI SATA controller driver for SigmaStar Mercury6.\n\n"
        "endif # ATA",
    )
    patch_once(
        "drivers/ata/Makefile",
        "ahci_sstar_mercury6.o",
        "libata-$(CONFIG_PATA_TIMINGS)\t+= libata-pata-timings.o",
        "libata-$(CONFIG_PATA_TIMINGS)\t+= libata-pata-timings.o\n"
        "obj-$(CONFIG_AHCI_SSTAR_MERCURY6)\t+= ahci_sstar_mercury6.o libahci.o libahci_platform.o",
    )

    # SPI FSP (NOR)
    patch_once(
        "drivers/spi/Kconfig",
        "config SPI_SSTAR_FSP",
        "endif # SPI",
        "config SPI_SSTAR_FSP\n"
        '\ttristate "SigmaStar Mercury6 FSP SPI-NOR controller"\n'
        "\tdepends on SPI_MEM\n"
        "\thelp\n"
        "\t  FSP controller driver for SigmaStar Mercury6 SPI NOR flash.\n\n"
        "endif # SPI",
    )
    patch_once(
        "drivers/spi/Makefile",
        "spi-sstar-fsp.o",
        "obj-$(CONFIG_SPI_SLAVE_SYSTEM_CONTROL)\t+= spi-slave-system-control.o",
        "obj-$(CONFIG_SPI_SLAVE_SYSTEM_CONTROL)\t+= spi-slave-system-control.o\n"
        "obj-$(CONFIG_SPI_SSTAR_FSP)\t\t+= spi-sstar-fsp.o",
    )

    # GPIO
    patch_once(
        "drivers/gpio/Kconfig",
        "config GPIO_SSTAR_MERCURY6",
        "endmenu\n\nendif",
        "config GPIO_SSTAR_MERCURY6\n"
        '\tbool "SigmaStar Mercury6 GPIO support"\n'
        "\tdepends on OF_GPIO\n"
        "\thelp\n"
        "\t  GPIO controller driver for SigmaStar Mercury6 (163 SoC pins).\n\n"
        "endmenu\n\nendif",
    )
    patch_once(
        "drivers/gpio/Makefile",
        "gpio-sstar-mercury6.o",
        "obj-$(CONFIG_GPIO_ZYNQMP_MODEPIN)\t+= gpio-zynqmp-modepin.o",
        "obj-$(CONFIG_GPIO_ZYNQMP_MODEPIN)\t+= gpio-zynqmp-modepin.o\n"
        "obj-$(CONFIG_GPIO_SSTAR_MERCURY6)\t+= gpio-sstar-mercury6.o",
    )

    # USB EHCI + RIU 16-bit stride quirk
    ehci_h = os.path.join(kdir, "drivers/usb/host/ehci.h")
    ehci_txt = open(ehci_h).read()
    if "sstar_riu:1" not in ehci_txt:
        old_flag = "\tunsigned\t\tzx_wakeup_clear_needed:1;"
        if old_flag not in ehci_txt:
            sys.exit("ERROR: sstar_riu anchor missing in ehci.h")
        ehci_txt = ehci_txt.replace(
            old_flag,
            old_flag + "\n\tunsigned\t\tsstar_riu:1;",
            1,
        )
        old_readl = (
            "static inline unsigned int ehci_readl(const struct ehci_hcd *ehci,\n"
            "\t\t__u32 __iomem *regs)\n{\n"
        )
        new_readl = (
            "static inline unsigned int ehci_sstar_readl(const struct ehci_hcd *ehci,\n"
            "\t\t__u32 __iomem *regs)\n{\n"
            "\tuintptr_t off = (uintptr_t)regs - (uintptr_t)ehci->caps;\n"
            "\tvoid __iomem *addr;\n"
            "\tu32 val;\n\n"
            "\tif (off == 0x50)\n\t\treturn 1;\n"
            "\tif (off == 0x54)\n\t\toff = 0x30;\n"
            "\taddr = (void __iomem *)ehci->caps + (off << 1);\n"
            "\tval = readw(addr) | ((u32)readw(addr + 4) << 16);\n"
            "\tif (off == 0x04 && !(val & 0xf))\n\t\tval |= 1;\n"
            "\treturn val;\n}\n\n"
            "static inline void ehci_sstar_writel(const struct ehci_hcd *ehci,\n"
            "\t\tconst unsigned int val, __u32 __iomem *regs)\n{\n"
            "\tuintptr_t off = (uintptr_t)regs - (uintptr_t)ehci->caps;\n"
            "\tvoid __iomem *addr;\n\n"
            "\tif (off == 0x50)\n\t\treturn;\n"
            "\tif (off == 0x54)\n\t\toff = 0x30;\n"
            "\taddr = (void __iomem *)ehci->caps + (off << 1);\n"
            "\twritew(val & 0xffff, addr);\n"
            "\twritew(val >> 16, addr + 4);\n}\n\n"
            + old_readl
            + "\tif (ehci->sstar_riu)\n\t\treturn ehci_sstar_readl(ehci, regs);\n"
        )
        if old_readl not in ehci_txt:
            sys.exit("ERROR: ehci_readl anchor missing in ehci.h")
        ehci_txt = ehci_txt.replace(old_readl, new_readl, 1)
        old_writel = (
            "static inline void ehci_writel(const struct ehci_hcd *ehci,\n"
            "\t\tconst unsigned int val, __u32 __iomem *regs)\n{\n"
        )
        if old_writel not in ehci_txt:
            sys.exit("ERROR: ehci_writel anchor missing in ehci.h")
        ehci_txt = ehci_txt.replace(
            old_writel,
            old_writel + "\tif (ehci->sstar_riu) {\n\t\tehci_sstar_writel(ehci, val, regs);\n\t\treturn;\n\t}\n",
            1,
        )
        open(ehci_h, "w").write(ehci_txt)

    patch_once(
        "drivers/usb/host/Kconfig",
        "config USB_EHCI_SSTAR_MERCURY6",
        "\t  Only needed if the kernel is running in a Xen guest and generic\n\t  access to a USB device is needed.",
        "\t  Only needed if the kernel is running in a Xen guest and generic\n\t  access to a USB device is needed.\n\n"
        "config USB_EHCI_SSTAR_MERCURY6\n"
        '\ttristate "SigmaStar Mercury6 EHCI USB 2.0 Host support"\n'
        "\tdepends on USB_EHCI_HCD\n"
        "\thelp\n"
        "\t  EHCI USB 2.0 host driver for SigmaStar Mercury6.",
    )
    patch_once(
        "drivers/usb/host/Makefile",
        "ehci-sstar-mercury6.o",
        "obj-$(CONFIG_USB_XEN_HCD)\t+= xen-hcd.o",
        "obj-$(CONFIG_USB_XEN_HCD)\t+= xen-hcd.o\n"
        "obj-$(CONFIG_USB_EHCI_SSTAR_MERCURY6)\t+= ehci-sstar-mercury6.o",
    )

    # EMAC Ethernet
    patch_once(
        "drivers/net/ethernet/Kconfig",
        "config SSTAR_EMAC",
        "endif # ETHERNET",
        "config SSTAR_EMAC\n"
        '\ttristate "SigmaStar Mercury6 EMAC Ethernet support"\n'
        "\tdepends on HAS_IOMEM && NETDEVICES && ETHERNET\n"
        "\tselect PHYLIB\n"
        "\thelp\n"
        "\t  Ethernet MAC and internal Albany PHY driver for SigmaStar Mercury6.\n\n"
        "endif # ETHERNET",
    )
    patch_once(
        "drivers/net/ethernet/Makefile",
        "sstar_emac.o",
        "obj-$(CONFIG_NET_VENDOR_PENSANDO) += pensando/",
        "obj-$(CONFIG_NET_VENDOR_PENSANDO) += pensando/\n"
        "obj-$(CONFIG_SSTAR_EMAC) += sstar_emac.o",
    )

    # Mercury6 SMP: route CPU1 through Secure-SVC -> NS-HYP + GICR1 trampoline
    patch_once(
        "arch/arm/mach-mstar/Makefile",
        "mercury6_smp_head.o",
        "obj-$(CONFIG_ARCH_MSTARV7) += mstarv7.o",
        "obj-$(CONFIG_ARCH_MSTARV7) += mstarv7.o\n"
        "obj-$(CONFIG_SMP) += mercury6_smp_head.o",
    )
    patch_once(
        "arch/arm/mach-mstar/mstarv7.c",
        "sstar_mercury6_secondary_startup",
        "#ifdef CONFIG_SMP\n"
        "static int mstarv7_boot_secondary(unsigned int cpu, struct task_struct *idle)\n"
        "{\n"
        "\tstruct device_node *np;\n"
        "\tu32 bootaddr = (u32) __pa_symbol(secondary_startup_arm);",
        "#ifdef CONFIG_SMP\n"
        "extern asmlinkage void sstar_mercury6_secondary_startup(void);\n\n"
        "static int mstarv7_boot_secondary(unsigned int cpu, struct task_struct *idle)\n"
        "{\n"
        "\tstruct device_node *np;\n"
        "\tu32 bootaddr = (u32) __pa_symbol(\n"
        "\t\tof_machine_is_compatible(\"sstar,mercury6\") ?\n"
        "\t\t(void *)sstar_mercury6_secondary_startup :\n"
        "\t\t(void *)secondary_startup_arm);",
    )
    patch_once(
        "arch/arm/mach-mstar/mstarv7.c",
        "MSTARV7_CPU1_UNLOCK_MAGIC &&",
        "\t/* unlock the second cpu */\n"
        "\twritew(MSTARV7_CPU1_UNLOCK_MAGIC, smpctrl + MSTARV7_CPU1_UNLOCK);\n\n"
        "\t/* and away we go...*/\n"
        "\tarch_send_wakeup_ipi_mask(cpumask_of(cpu));",
        "\t(void)readw(smpctrl + MSTARV7_CPU1_BOOT_ADDR_LOW);\n"
        "\t(void)readw(smpctrl + MSTARV7_CPU1_BOOT_ADDR_HIGH);\n\n"
        "\t/* unlock the second cpu */\n"
        "\twritew(MSTARV7_CPU1_UNLOCK_MAGIC, smpctrl + MSTARV7_CPU1_UNLOCK);\n"
        "\tif (of_machine_is_compatible(\"sstar,mercury6\")) {\n"
        "\t\tint loops = 10000;\n\n"
        "\t\twhile (readw(smpctrl + MSTARV7_CPU1_UNLOCK) != MSTARV7_CPU1_UNLOCK_MAGIC &&\n"
        "\t\t       --loops > 0)\n"
        "\t\t\twritew(MSTARV7_CPU1_UNLOCK_MAGIC, smpctrl + MSTARV7_CPU1_UNLOCK);\n"
        "\t\tdsb(ishst);\n"
        "\t\tsev();\n"
        "\t}\n\n"
        "\t/* and away we go...*/\n"
        "\tarch_send_wakeup_ipi_mask(cpumask_of(cpu));",
    )

    # UART 8250: SigmaStar Mercury6 UART asserts IIR_BUSY (0x07) until USR (reg 7) is read
    patch_once(
        "drivers/tty/serial/8250/8250_port.c",
        "UART_IIR_BUSY",
        "\tiir = serial_port_in(port, UART_IIR);\n"
        "\tret = serial8250_handle_irq(port, iir);",
        "\tiir = serial_port_in(port, UART_IIR);\n"
        "\tret = serial8250_handle_irq(port, iir);\n"
        "\tif (!ret && (iir & UART_IIR_BUSY) == UART_IIR_BUSY) {\n"
        "\t\t(void)serial_port_in(port, UART_SCR);\n"
        "\t\tret = 1;\n"
        "\t}",
    )

    env = dict(os.environ, ARCH="arm", CROSS_COMPILE=cross)

    # 2) BusyBox (static)
    print("[2] build static BusyBox")
    bobj = os.path.join(obj, "busybox")
    os.makedirs(bobj, exist_ok=True)
    shutil.copy(os.path.join(NEW_SYS, "configs", "busybox.config"),
                os.path.join(bobj, ".config"))
    # BusyBox kconfig has 'oldconfig' (not Linux's 'olddefconfig'); feed empty
    # answers so any new symbol takes its default, non-interactively.
    sh(f"yes '' | make -C {bdir} O={bobj} oldconfig", env=env)
    sh(["make", "-C", bdir, f"O={bobj}", f"-j{os.cpu_count()}"], env=env)
    busybox = os.path.join(bobj, "busybox")

    # 3) initramfs list (overlay staged to space-free path)
    print("[3] stage overlay + generate initramfs list")
    stage = os.path.join(obj, "overlay")
    if os.path.exists(stage):
        shutil.rmtree(stage)
    shutil.copytree(os.path.join(NEW_SYS, "rootfs", "overlay"), stage, symlinks=True)
    initlist = os.path.join(obj, "initramfs.list")
    sh([sys.executable, "-I", os.path.join(HERE, "gen_initramfs_list.py"),
        stage, busybox, initlist])

    # 4) kernel config + zImage
    print("[4] configure + build kernel zImage")
    kobj = os.path.join(obj, "linux")
    os.makedirs(kobj, exist_ok=True)
    sh(["make", "-C", kdir, f"O={kobj}", "multi_v7_defconfig"], env=env)
    frag = open(os.path.join(NEW_SYS, "configs", "linux.fragment")).read().splitlines()
    with open(os.path.join(kobj, ".config"), "a") as f:
        for ln in frag:
            s = ln.strip()
            if not s:
                continue
            if s.startswith("# CONFIG_") or not s.startswith("#"):
                f.write(ln + "\n")
        f.write(f'CONFIG_INITRAMFS_SOURCE="{initlist}"\n')
    sh(["make", "-C", kdir, f"O={kobj}", "olddefconfig"], env=env)
    jobs = min(os.cpu_count() or 4, 8)
    sh(["make", "-C", kdir, f"O={kobj}", f"-j{jobs}", "zImage"], env=env)
    zimage = os.path.join(kobj, "arch/arm/boot/zImage")

    # 5) DTB (self-contained, host dtc)
    print("[5] compile board DTB")
    dts = os.path.join(NEW_SYS, "board/xvr301-04g3/mercury6-xvr301.dts")
    dtb = os.path.join(obj, "mercury6-xvr301.dtb")
    sh(["dtc", "-I", "dts", "-O", "dtb", "-o", dtb, dts])

    # 6) boot-shim + zImage + appended DTB -> legacy uImage
    #    The shim (board/xvr301-04g3/boot-shim.S) runs first at KERNEL_LOAD. The
    #    SoC boots the kernel in SECURE SVC with the GICv3 system-register CPU
    #    interface disabled by the vendor firmware; the shim drops into Monitor
    #    (SMC) to set ICC_MSRE, enables ICC_SRE, prints a UART heartbeat with the
    #    live ICC_SRE readback, then jumps to the zImage located ZOFF bytes later.
    #    Without it the GIC-500 cannot be enabled and Linux panics at GIC init.
    print("[6] assemble boot-shim + wrap uImage (shim + zImage + appended DTB)")
    ZOFF = 0x400
    shim_s = os.path.join(NEW_SYS, "board/xvr301-04g3/boot-shim.S")
    shim_o = os.path.join(obj, "boot-shim.o")
    shim_b = os.path.join(obj, "boot-shim.bin")
    sh([cross + "as", "-mcpu=cortex-a53", shim_s, "-o", shim_o], env=env)
    sh([cross + "objcopy", "-O", "binary", shim_o, shim_b], env=env)
    shim = open(shim_b, "rb").read()
    if len(shim) > ZOFF:
        sys.exit(f"boot-shim {len(shim)} bytes exceeds ZOFF {ZOFF:#x}")
    shim += b"\x00" * (ZOFF - len(shim))
    zdtb = os.path.join(obj, "zImage-dtb-shim")
    with open(zdtb, "wb") as o:
        o.write(shim)
        o.write(open(zimage, "rb").read())
        o.write(open(dtb, "rb").read())
    uimage = os.path.join(obj, "uImage")
    sh(["mkimage", "-A", "arm", "-O", "linux", "-T", "kernel", "-C", "none",
        "-a", hex(KERNEL_LOAD), "-e", hex(KERNEL_LOAD),
        "-n", "XVR301-M6-mainline+shim", "-d", zdtb, uimage])

    # 7) Program.bin (replace uImage; empty rootfs/app slots)
    print("[7] pack Program.mainline.bin")
    program = os.path.join(NEW_SYS, "bin", "Program.mainline.bin")
    sh([sys.executable, "-I", os.path.join(HERE, "pack_program_bin.py"),
        "--stock", os.path.join(FW_DIR, "Program.bin"),
        "--out", program,
        "--replace", f"uImage={uimage}",
        "--empty", "program.img", "--empty", "config.img",
        "--empty", "activex.img", "--empty", "res_compress.tar.gz",
        "--empty", "custom.zip"])

    # 8) collect artifacts + manifest
    print("[8] copy artifacts + manifest")
    bind = os.path.join(NEW_SYS, "bin")
    for s, d in [(zimage, "zImage.mainline"), (dtb, "mercury6-xvr301.dtb"),
                 (uimage, "uImage.mainline"), (busybox, "busybox"),
                 (initlist, "initramfs.list"), (zdtb, "zImage-dtb-shim.mainline")]:
        shutil.copy(s, os.path.join(bind, d))
    manifest = {
        "built": time.strftime("%Y-%m-%d %H:%M:%S"),
        "linux": LINUX_VER, "busybox": BUSYBOX_VER,
        "toolchain": TC_NAME,
        "kernel_load": hex(KERNEL_LOAD), "shim_zoff": hex(ZOFF),
        "artifacts": {},
    }
    sums = []
    for name in ["Program.mainline.bin", "uImage.mainline", "zImage.mainline",
                 "mercury6-xvr301.dtb", "busybox"]:
        p = os.path.join(bind, name)
        manifest["artifacts"][name] = {"size": os.path.getsize(p),
                                       "sha256": sha256(p)}
        sums.append(f"{manifest['artifacts'][name]['sha256']}  {name}")
    json.dump(manifest, open(os.path.join(bind, "manifest.mainline.json"), "w"), indent=2)
    open(os.path.join(bind, "SHA256SUMS.mainline"), "w").write("\n".join(sums) + "\n")

    print(f"\nDONE in {time.time()-t0:.0f}s. Artifacts in {bind}")
    for name, info in manifest["artifacts"].items():
        print(f"  {name:28} {info['size']:>10} bytes")

if __name__ == "__main__":
    main()
