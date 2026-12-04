#!/usr/bin/env python3
"""Pack a UNIVIEW 'GNVR' Program.bin container for the XVR301-04G3.

Format (reverse-engineered from the stock Program.bin, see docs/IMAGE_FORMAT.md):
  0x000..0x100  text header ($-delimited version/model strings)
  0x100         model string "XVR301-04G3$0\r\n"
  0x600..0x700  256-byte block (vendor RSA-2048 signature; we zero it - unsigned)
  0x800         u32 file count, then N entries of 0x90 bytes:
                  +0x04 name[64] (NUL-padded)
                  +0x84 u32 size            (component byte length)
                  +0x88 u32 payload_offset  (offset of data within Program.bin)
                  +0x8C u32 flash_offset     (target NOR offset)
  0x1000        payloads, concatenated in table order (empty slots contribute none)

This rebuilds the container: header + signature region are copied from the stock
image (signature zeroed), the file table and payloads are regenerated. Components
can be kept from stock, replaced from a file, or emptied.
"""
import argparse, struct, sys, os, hashlib

ENTRY = 0x90
TABLE_OFF = 0x800
PAYLOAD_START = 0x1000
NAME_OFF = 0x04
SIZE_OFF = 0x84
POFF_OFF = 0x88
FOFF_OFF = 0x8C
SIG_OFF, SIG_END = 0x600, 0x700

def parse(stock):
    count = struct.unpack_from('<I', stock, TABLE_OFF)[0]
    comps = []
    for i in range(count):
        base = TABLE_OFF + i * ENTRY
        name = stock[base + NAME_OFF: base + NAME_OFF + 64].split(b'\x00')[0].decode('latin1')
        size = struct.unpack_from('<I', stock, base + SIZE_OFF)[0]
        poff = struct.unpack_from('<I', stock, base + POFF_OFF)[0]
        foff = struct.unpack_from('<I', stock, base + FOFF_OFF)[0]
        data = stock[poff:poff + size] if size else b''
        comps.append({'name': name, 'size': size, 'poff': poff,
                      'foff': foff, 'data': data})
    return count, comps

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--stock', required=True, help='stock Program.bin (template)')
    ap.add_argument('--out', required=True)
    ap.add_argument('--replace', action='append', default=[],
                    metavar='NAME=FILE', help='replace component NAME with FILE')
    ap.add_argument('--empty', action='append', default=[],
                    metavar='NAME', help='empty component NAME (size 0)')
    ap.add_argument('--keep-signature', action='store_true',
                    help='keep the stock 0x600 signature bytes (default: zero)')
    args = ap.parse_args()

    stock = bytearray(open(args.stock, 'rb').read())
    count, comps = parse(stock)
    by = {c['name']: c for c in comps}

    for spec in args.replace:
        name, _, path = spec.partition('=')
        if name not in by:
            sys.exit(f"replace: unknown component {name!r}")
        by[name]['data'] = open(path, 'rb').read()
    for name in args.empty:
        if name not in by:
            sys.exit(f"empty: unknown component {name!r}")
        by[name]['data'] = b''

    # Build output: 0x1000-byte header copied from stock, table+payloads rebuilt.
    out = bytearray(stock[:PAYLOAD_START])
    if not args.keep_signature:
        out[SIG_OFF:SIG_END] = b'\x00' * (SIG_END - SIG_OFF)
    # clear old table + padding region
    out[TABLE_OFF:PAYLOAD_START] = b'\x00' * (PAYLOAD_START - TABLE_OFF)
    struct.pack_into('<I', out, TABLE_OFF, count)

    for i, c in enumerate(comps):          # preserve original order
        base = TABLE_OFF + i * ENTRY
        nb = c['name'].encode('latin1')[:63]
        out[base + NAME_OFF: base + NAME_OFF + len(nb)] = nb
        data = c['data']
        if data:
            poff = len(out)
            out += data
            size = len(data)
        else:
            poff, size = 0, 0
        struct.pack_into('<I', out, base + SIZE_OFF, size)
        struct.pack_into('<I', out, base + POFF_OFF, poff)
        struct.pack_into('<I', out, base + FOFF_OFF, c['foff'])

    open(args.out, 'wb').write(out)
    print(f"wrote {args.out}  ({len(out)} bytes)  sha256={hashlib.sha256(out).hexdigest()}")
    print(f"{'component':20} {'size':>10} {'payload_off':>12} {'flash_off':>10}")
    _, newc = parse(bytearray(out))
    for c in newc:
        print(f"{c['name']:20} {c['size']:>10} 0x{c['poff']:08x}   0x{c['foff']:08x}")

if __name__ == '__main__':
    main()
