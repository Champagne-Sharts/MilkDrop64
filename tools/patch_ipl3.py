#!/usr/bin/env python3
"""Make a real-hardware MilkDrop64 ROM by copying signed boot code (IPL3) from a ROM you own
that already boots on your console.
usage: patch_ipl3.py MilkDrop64.z64 donor.(z64|v64|n64) [out.z64]

Donor types:
  libdragon open-source IPL3 (two-stage, Unlicense)  -> copies 0x40 .. "TOC0" table (shareable)
  CIC-6102 boot code (most 1990s homebrew demos)      -> copies 0x40 .. 0xFFF (Nintendo code: keep private)"""
import sys, zlib, struct

def normalize(d):
    if d[:4] == b"\x80\x37\x12\x40": return bytearray(d)
    if d[:4] == b"\x37\x80\x40\x12":   # .v64: byte-swapped halfwords
        b = bytearray(d); b[0::2], b[1::2] = d[1::2], d[0::2]; return b
    if d[:4] == b"\x40\x12\x37\x80":   # .n64: little-endian words
        b = bytearray(len(d))
        for i in range(0, len(d) - 3, 4): b[i:i + 4] = d[i:i + 4][::-1]
        return b
    raise SystemExit("donor is not an N64 ROM (unknown byte order)")

def cic6102_checksum(rom):
    M = 0xFFFFFFFF
    t1 = t2 = t3 = t4 = t5 = t6 = 0xF8CA4DDC
    for i in range(0x1000, 0x101000, 4):
        d = int.from_bytes(rom[i:i + 4], 'big')
        if (t6 + d) & M < t6: t4 = (t4 + 1) & M
        t6 = (t6 + d) & M; t3 ^= d
        sh = d & 31; r = ((d << sh) | (d >> (32 - sh))) & M if sh else d
        t5 = (t5 + r) & M
        t2 = t2 ^ r if t2 > d else t2 ^ t6 ^ d
        t1 = (t1 + (t5 ^ d)) & M
    return t6 ^ t4 ^ t3, t5 ^ t2 ^ t1

def patch(base, donor):
    base = bytearray(base); donor = normalize(donor)
    if base[:4] != b"\x80\x37\x12\x40": raise SystemExit("base ROM must be the .z64 from the build")
    our_elf = base.find(b"\x7fELF", 0x1000)
    toc = donor.find(b"TOC0", 0x1000, 0x4000)
    if toc > 0:
        kind, end = "libdragon", toc
    elif zlib.crc32(bytes(donor[0x40:0x1000])) == 0x90BB6CB5:
        kind, end = "6102", 0x1000
    else:
        delf = donor.find(b"\x7fELF", 0x1000, 0x8000)
        if delf > 0 and delf % 256 == 0: kind, end = "libdragon (no TOC)", delf
        else: raise SystemExit("unknown donor boot code (CRC32 %08x); use a libdragon game or a CIC-6102 homebrew ROM"
                               % zlib.crc32(bytes(donor[0x40:0x1000])))
    if our_elf < 0 or end > our_elf: raise SystemExit("donor boot code (0x40..0x%x) would overwrite the program ELF" % end)
    base[0x40:end] = donor[0x40:end]
    c1, c2 = cic6102_checksum(base)
    base[0x10:0x18] = struct.pack(">II", c1, c2)
    return base, kind, end

if __name__ == "__main__":
    if len(sys.argv) < 3: print(__doc__); sys.exit(1)
    out = sys.argv[3] if len(sys.argv) > 3 else sys.argv[1].replace(".z64", "_hw.z64")
    rom, kind, end = patch(open(sys.argv[1], "rb").read(), open(sys.argv[2], "rb").read())
    open(out, "wb").write(rom)
    print("patched with %s boot code (0x40..0x%x) -> %s" % (kind, end, out))
    if kind == "6102": print("note: this boot code is Nintendo's; keep the patched ROM for personal use")
