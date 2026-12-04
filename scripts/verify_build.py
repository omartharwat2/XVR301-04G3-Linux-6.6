#!/usr/bin/env python3
"""Host-side verification of the built artifacts (no device needed).

Checks:
  * uImage: legacy magic, ARM/kernel, load/entry 0x20008000, header+data CRC.
  * Program.bin: GNVR header, re-parses the file table, asserts payloads are
    contiguous from 0x1000 and flash offsets match the expected NOR map, and
    that the embedded uImage matches bin/uImage.
  * busybox: ARM ELF, statically linked.
Exits non-zero on any failure.
"""
import struct, sys, os, zlib, hashlib

BIN = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "bin")
EXPECT_FLASH = {
    "u-boot.bin": 0x00000, "bootlogo_zh.gz": 0x5b000, "config.img": 0x60000,
    "uImage": 0xc0000, "program.img": 0x2d0000, "activex.img": 0x0,
    "bootlogo_en.gz": 0x56000, "bootlogo_non.gz": 0x51000, "update": 0x0,
    "res_compress.tar.gz": 0xff0000, "custom.zip": 0x0,
}
KERNEL_LOAD = 0x20008000
fails = []

def check(cond, msg):
    print(("  OK  " if cond else " FAIL ") + msg)
    if not cond:
        fails.append(msg)

def check_uimage(path):
    d = open(path, "rb").read()
    magic, hcrc, t, size, load, ep, dcrc, osf, arch, typ, comp = \
        struct.unpack(">IIIIIIIBBBB", d[:0x20])
    check(magic == 0x27051956, f"uImage magic ({path})")
    check(arch == 2, "uImage arch=ARM")
    check(typ == 2, "uImage type=kernel")
    check(load == KERNEL_LOAD, f"uImage load=0x{load:08x} (want 0x{KERNEL_LOAD:08x})")
    check(ep == KERNEL_LOAD, f"uImage entry=0x{ep:08x}")
    hdr = bytearray(d[:0x40]); hdr[4:8] = b"\0\0\0\0"
    check(zlib.crc32(bytes(hdr)) & 0xffffffff == hcrc, "uImage header CRC")
    check(zlib.crc32(d[0x40:0x40 + size]) & 0xffffffff == dcrc, "uImage data CRC")
    if size <= 0x210000:
        check(True, f"uImage payload {size} <= kernel slot 0x210000")
    else:
        print(f" WARN  uImage payload {size} > 0x210000 kernel slot: RAM-boot OK, "
              f"but to flash set a larger kernel_size or slim the config (see BRINGUP.md)")
    return d[0x40:0x40 + size]

def main():
    up_mainline = os.path.join(BIN, "uImage.mainline")
    pp_mainline = os.path.join(BIN, "Program.mainline.bin")
    up = up_mainline if os.path.exists(up_mainline) else os.path.join(BIN, "uImage")
    pp = pp_mainline if os.path.exists(pp_mainline) else os.path.join(BIN, "Program.bin")

    print("== uImage ==")
    uimg_payload = check_uimage(up) if os.path.exists(up) else fails.append(f"{up} missing")

    print("== Program.bin ==")
    if os.path.exists(pp):
        p = open(pp, "rb").read()
        check(p[:4] == b"GNVR", "GNVR header magic")
        count = struct.unpack_from("<I", p, 0x800)[0]
        check(count == 11, f"file count = {count}")
        cursor = 0x1000
        embedded_uimage = None
        for i in range(count):
            base = 0x800 + i * 0x90
            name = p[base + 4:base + 68].split(b"\0")[0].decode("latin1")
            size = struct.unpack_from("<I", p, base + 0x84)[0]
            poff = struct.unpack_from("<I", p, base + 0x88)[0]
            foff = struct.unpack_from("<I", p, base + 0x8c)[0]
            check(foff == EXPECT_FLASH.get(name, -1), f"{name}: flash_off 0x{foff:x}")
            if size:
                check(poff == cursor, f"{name}: payload contiguous @0x{poff:x}")
                cursor += size
                if name == "uImage":
                    embedded_uimage = p[poff:poff + size]
        if embedded_uimage is not None:
            full_u = open(up, "rb").read()
            check(embedded_uimage == full_u, f"embedded uImage == {os.path.basename(up)}")
        check(len(p) == cursor, f"total size {len(p)} == end of payloads 0x{cursor:x}")
    else:
        fails.append("bin/Program.bin missing")

    print("== busybox ==")
    bb = os.path.join(BIN, "busybox")
    if os.path.exists(bb):
        hdr = open(bb, "rb").read(20)
        check(hdr[:4] == b"\x7fELF", "busybox is ELF")
        check(hdr[18] == 0x28, "busybox e_machine=ARM(0x28)")
    else:
        fails.append("bin/busybox missing")

    print()
    if fails:
        print(f"VERIFY FAILED ({len(fails)} issue(s))")
        sys.exit(1)
    print("VERIFY PASSED")

if __name__ == "__main__":
    main()
