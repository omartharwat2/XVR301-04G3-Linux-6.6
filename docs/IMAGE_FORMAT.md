# UNIVIEW `Program.bin` (GNVR) container format

Reverse-engineered from the stock `../Program.bin` and verified against
`../NOR_FLASH.bin`. `scripts/pack_program_bin.py` reproduces it exactly
(a no-op repack of the stock image reproduces every payload offset).

## Layout

| offset | size | meaning |
|-------:|-----:|---------|
| 0x000 | 0x100 | text header, `$`-delimited: `GNVRV300R005B15D009SP75$ENVR$B3509P75$…$XVR-B3515.9.75$` |
| 0x100 |      | model string `XVR301-04G3$0\r\n` |
| 0x100–0x600 | | zero padding |
| 0x600 | 0x100 | 256-byte block — vendor **RSA-2048 signature** (see SIGNATURE.md). We zero it. |
| 0x700–0x800 | | zero padding |
| 0x800 | 4 | `u32 file_count` (= 11) — this dword overlaps entry[0]'s first field |
| 0x800 | 11×0x90 | file table (entries below) |
| 0x1000 | … | payloads, concatenated in table order; empty slots contribute nothing |

## File-table entry (0x90 bytes)

| field | offset in entry | type | meaning |
|-------|----------------:|------|---------|
| name  | +0x04 | char[64] | NUL-padded component name |
| size  | +0x84 | u32 LE | component byte length (0 = slot empty) |
| payload_offset | +0x88 | u32 LE | offset of the data **within Program.bin** |
| flash_offset   | +0x8C | u32 LE | target **NOR** offset for the component |

(entry[0]'s +0x00 dword carries the file count; entries 1..10 have +0x00 = 0.)

## Components and NOR flash map (stock image)

| # | name | flash_offset | stock size | notes |
|--:|------|-------------:|-----------:|-------|
| 0 | u-boot.bin | 0x00000 | 0x4dc08 | bootloader |
| 1 | bootlogo_zh.gz | 0x5b000 | 0x48e6 | |
| 2 | config.img | 0x60000 | 0 (empty) | |
| 3 | uImage | **0xc0000** | 0x20a9c0 | ARM/LZMA, load/entry 0x20008000; partition 0x210000 (env `kernel_size`) |
| 4 | program.img | **0x2d0000** | 0xc61000 | **squashfs v4 / XZ / 1 MiB block** = `/dev/mtdblock5` |
| 5 | activex.img | 0x00000 | 0 (empty) | |
| 6 | bootlogo_en.gz | 0x56000 | 0x4b8d | logo shown at boot |
| 7 | bootlogo_non.gz | 0x51000 | 0x48ef | |
| 8 | update | 0x00000 | 0x6264c | updater helper (not flashed to 0) |
| 9 | res_compress.tar.gz | 0xff0000 | 0 (empty) | |
| 10 | custom.zip | 0x00000 | 0 (empty) | |

Other flash landmarks (from U-Boot): env @0x50000, MXP partition @0xc000.

## What this build's Program.bin contains (Stage 1)

`u-boot.bin` + `bootlogo_*` + `update` are copied **unchanged** from stock;
`uImage` is **replaced** with our mainline kernel (zImage + appended DTB,
embedded initramfs); `program.img`/`config.img`/`activex.img`/
`res_compress.tar.gz`/`custom.zip` are **empty** (the rootfs lives inside the
kernel's initramfs, so no separate NOR rootfs is written at Stage 1).
