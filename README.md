# XVR301-04G3-Linux-6.6

Linux 6.6 port and firmware build workspace for the **UNIVIEW XVR301-04G3** DVR,
based on the **SigmaStar Mercury6 / SSC017A** platform.

**Developer and port maintainer: [Omar Tharwat](https://github.com/omartharwat2).**
This is my independent device port. My work covers board bring-up, hardware
adaptation, drivers, boot integration, root filesystem integration, build tools,
and documentation. Linux, BusyBox, and other upstream or vendor components
remain the work of their respective authors.

I undertook this port because I could not find publicly available source code
for my exact device on the internet. It uses upstream projects, analysis of the
stock firmware and device tree, and observations from the device. This is an
independent project with no affiliation with UNIVIEW or SigmaStar.

## Hardware

| Component | Target |
| --- | --- |
| Device | UNIVIEW XVR301-04G3 |
| SoC | SigmaStar Mercury6, SSC017A-S01A-S |
| CPU | Two Cortex-A53 cores, running 32-bit ARM / AArch32 |
| Memory | 256 MiB DRAM; the board DT reserves the vendor monitor area |
| Flash | 16 MiB SPI NOR |
| Bootloader | Vendor U-Boot 2015.01 |
| Console | UART `ttyS0`, 115200 baud, 8N1 |
| Kernel source pin | Linux 6.6.163 |
| Userland source pin | BusyBox 1.38.0, statically linked with musl |

See [hardware notes](docs/HARDWARE.md) and the board DTS for register-level
details. Some older notes describe earlier bring-up stages; the source tree and
current mainline build manifest describe the files included here.

## Project status

The project contains two build paths:

- **Mainline port:** `uImage.mainline` contains a boot shim, a locally built
  Linux 6.6 kernel, an embedded BusyBox initramfs, and an appended board DTB.
- **Stock-kernel fallback:** `program.img` is a fresh BusyBox SquashFS root
  filesystem intended for the original vendor kernel. `uImage.stock` and
  `program.img.stock` are retained as recovery/reference artifacts.

The recorded bring-up status in `bin/manifest.json` reports mainline boot after
the GICv3 SRE shim was introduced, with userspace `/init` still under debugging
at that checkpoint. The latest `bin/manifest.mainline.json` records a later
build dated **2026-12-04**. A successful host build or image check does not
establish that every peripheral works on the device.

The current source includes:

- Secure-SVC to non-secure Hyp boot handling and GICv3 setup.
- A Mercury6 secondary-CPU trampoline and SMP integration.
- UART integration and the board device tree.
- Drivers for FSP SPI NOR, GPIO, EHCI USB, SATA AHCI, and EMAC Ethernet.
- GPIO LED/buzzer definitions, init scripts, and firmware-container tooling.

These drivers are included in the build configuration; full hardware validation
is ongoing. Display/HDMI, video capture/encoding, audio, and the vendor DVR
application are outside the current port. This is a Linux bring-up environment,
not a complete replacement for the original recorder application.

## Included binaries

**All files in `bin/` are intentionally versioned**, including built firmware,
recovery files, probes, manifests, and checksum lists. Source downloads,
toolchains, intermediate objects, and build logs are ignored.

| File | Purpose |
| --- | --- |
| `bin/uImage.mainline` | Kernel, boot shim, initramfs, and board DTB in a legacy uImage |
| `bin/zImage.mainline` | Built Linux kernel |
| `bin/zImage-dtb-shim.mainline` | Raw combined boot payload |
| `bin/mercury6-xvr301.dtb` | Compiled board device tree |
| `bin/Program.mainline.bin` | Unsigned GNVR container carrying the mainline kernel |
| `bin/busybox` | Static ARM BusyBox binary |
| `bin/program.img` | Custom SquashFS rootfs for the stock-kernel path |
| `bin/Program.bin` | Existing stock-kernel/custom-rootfs container, separate from the mainline image |
| `bin/uImage.stock`, `bin/program.img.stock` | Stock recovery/reference components |
| `bin/modeprobe.bin`, `bin/scrprobe.bin`, `bin/sre_enable.bin` | Low-level boot diagnostics |
| `bin/manifest.mainline.json`, `bin/SHA256SUMS.mainline` | Latest mainline build metadata and checksums |
| `bin/manifest.json`, `bin/SHA256SUMS` | Earlier snapshot metadata; some mainline entries are stale |

The current `uImage.mainline` is **11,536,557 bytes**, larger than the stock
`0x210000`-byte kernel partition. **Do not write this image using the stock
kernel erase size or stock flash layout.** A changed layout would overlap the
stock rootfs and requires a separate, verified recovery and partition plan.
The existing binaries have been preserved without rebuilding them.

## Build requirements

Use a Linux host with Bash, Python 3, GNU Make, GCC/build essentials, `tar`,
`xz`, `bzip2`, `patch`, `bc`, Flex, Bison, OpenSSL development headers, `dtc`,
and `mkimage`. The stock-kernel rootfs path also requires `mksquashfs`.

For Debian/Ubuntu, the relevant packages are typically:

```sh
sudo apt install build-essential python3 bc bison flex libssl-dev libelf-dev device-tree-compiler u-boot-tools squashfs-tools xz-utils bzip2 patch
```

The repository is the contents of the original `_new_sys` directory. A fresh
clone also needs these **external inputs**, which are not bundled here:

1. The original device `Program.bin` in the repository's parent directory.
   The packer uses it as the container template and preserves selected vendor
   components. `bin/Program.bin` is a different, generated image.
2. The Bootlin toolchain directory at
   `../mercury6-linux/toolchain/armv7-eabihf--musl--stable-2020.08-1/`, containing
   `bin/arm-linux-gcc` and matching tools.
3. Internet access to fetch the pinned Linux and BusyBox archives, or those
   archives placed in `downloads/` beforehand.

Keep a private copy of the original full NOR dump, firmware image, and bootloader
for recovery.

Example layout:

```text
firmware-work/
├── Program.bin                         # original vendor image
├── NOR_FLASH.bin                       # private recovery backup
├── mercury6-linux/toolchain/
│   └── armv7-eabihf--musl--stable-2020.08-1/
└── XVR301-04G3-Linux-6.6/               # this repository (originally _new_sys)
```

## Build and verify

Run from the repository root:

```sh
# Kbuild needs a build directory whose path contains no spaces.
M6_BUILD_ROOT=/tmp/xvr301-m6-build ./build.sh
```

The build copies the toolchain into that directory, fetches and SHA-256 checks
the pinned upstream sources, integrates the board code, builds BusyBox and Linux,
creates the images, and runs host verification. Outputs are copied into `bin/`;
logs are written under `logs/`. The default build root is a sibling of the
original firmware directory named `m6-build`; set `M6_BUILD_ROOT` explicitly
when using a different directory layout.

Check the included mainline artifacts without rebuilding:

```sh
python3 scripts/verify_build.py
(cd bin && sha256sum -c SHA256SUMS.mainline)
```

The verifier checks the uImage header and CRCs, load/entry addresses, GNVR
container layout and embedded image, and BusyBox ARM ELF identification. These
are host checks, not an on-device boot or peripheral test. The older general
`SHA256SUMS` file describes an earlier snapshot and is not the verification list
for the current mainline binaries.

To rebuild only the SquashFS rootfs using the included BusyBox binary:

```sh
python3 scripts/build_rootfs_squashfs.py --busybox bin/busybox --overlay rootfs/overlay --out bin/program.img
```

This separate command does not rebuild `bin/Program.bin` or its metadata.

## RAM boot and installation notes

Use the serial console and test the mainline image in RAM first. With
`uImage.mainline` available on your TFTP server and suitable U-Boot network
variables already set:

```text
tftp ${loadaddr} uImage.mainline
bootm ${loadaddr}
```

The observed load address is `0x20500000`. These commands do not erase or write
flash. The packed GNVR images are unsigned; acceptance by the vendor updater is
not established. The observed U-Boot path checks legacy-uImage CRCs.

Read [flashing notes](docs/FLASHING.md), [bring-up history](docs/BRINGUP.md),
[container format](docs/IMAGE_FORMAT.md), and [signature analysis](docs/SIGNATURE.md)
as engineering notes. **The older mainline flashing example in `FLASHING.md`
uses the stock kernel partition and is unsuitable for the current large image.**
The earlier GIC blocker in `BRINGUP.md` predates the included boot shim.

The supplied userspace is a development environment: its root account has an
empty password and its init script assigns `eth0` the static address
`192.168.0.13/24` when present. Configure access and networking for your setup.

## Repository layout

```text
build.sh                         Mainline build and verification entry point
bin/                             Tracked binaries and build metadata
board/xvr301-04g3/                Board DTS, boot shim, probes, and drivers
board/xvr301-04g3/reference/      Extracted vendor DTB/DTS for hardware reference
configs/                         Linux configuration fragment and BusyBox config
rootfs/overlay/                  Custom rootfs files and startup scripts
scripts/                         Source fetching, building, packing, and verification
downloads/                       Ignored upstream archives; tracked checksum pins
docs/                            Hardware, format, boot, and bring-up notes
COPYRIGHT                        Author attribution and component ownership
```

Customize `configs/linux.fragment`, `configs/busybox.config`, the board DTS,
drivers, and `rootfs/overlay/`, then rebuild. Large upstream source trees and
intermediate build products are deliberately kept outside Git.

## Copyright and attribution

**Copyright (c) 2026 Omar Tharwat (@omartharwat2)** for original contributions
to this device port, build integration, and documentation.

This credit applies to my contributions and does not claim authorship or
ownership of the Linux kernel, BusyBox, Bootlin toolchain, or vendor firmware.
Existing component licenses, SPDX identifiers, and third-party notices remain
applicable. There is no blanket relicensing of this repository or its binaries.
See [COPYRIGHT](COPYRIGHT) for the attribution notice.
