#!/usr/bin/env python3
"""Pack the MilkDrop64 ROM.
usage: mkrom.py out.z64 image.bin program.elf boot_stub.bin bank.bin [--donor ipl3.bin] [--name NAME]
Layout: 0x0 header | 0x40 boot code | 0x1000 flat image (6102-style) | ELF (libdragon IPL3) |
        0x100000 asset area: [u32 bank size, 12 bytes pad] bank | pad to 1 MB multiple. CRC last."""
import sys, struct, zlib

def cic6102_checksum(rom):
    M = 0xFFFFFFFF
    t1 = t2 = t3 = t4 = t5 = t6 = 0xF8CA4DDC
    for i in range(0x1000, 0x101000, 4):
        d = int.from_bytes(rom[i:i + 4], 'big')
        if (t6 + d) & M < t6: t4 = (t4 + 1) & M
        t6 = (t6 + d) & M
        t3 ^= d
        sh = d & 31
        r = ((d << sh) | (d >> (32 - sh))) & M if sh else d
        t5 = (t5 + r) & M
        t2 = t2 ^ r if t2 > d else t2 ^ t6 ^ d
        t1 = (t1 + (t5 ^ d)) & M
    return t6 ^ t4 ^ t3, t5 ^ t2 ^ t1

def build(out, image, elf, stub, bank, donor=None, name="MILKDROP64"):
    if len(image) > 0x100000 - 0x1000: raise SystemExit("flat image too big")
    elf_off = (0x1000 + len(image) + 0xFFF) & ~0xFFF
    if elf_off < 0x2000: elf_off = 0x2000
    ASSETS = 0x100000
    if elf_off + len(elf) > ASSETS: raise SystemExit("ELF overlaps asset area")
    size = ASSETS + 16 + len(bank)
    size = (size + 0xFFFFF) & ~0xFFFFF
    if size < 0x200000: size = 0x200000
    rom = bytearray(size)
    hdr = struct.pack(">IIII", 0x80371240, 0x0000000F, 0x80000400, 0x0000144C)
    rom[0:16] = hdr
    nm = name.encode()[:20].ljust(20, b' ')
    rom[0x20:0x34] = nm
    rom[0x3B:0x40] = b'N' + b'MD' + b'E' + b'\0'
    if donor:
        if 0x40 + len(donor) > elf_off: raise SystemExit("donor boot code would overwrite the ELF")
        boot = donor
    else:
        boot = stub
        if len(boot) > 0xFB0: raise SystemExit("stub too big")
    rom[0x1000:0x1000 + len(image)] = image
    rom[elf_off:elf_off + len(elf)] = elf
    rom[ASSETS:ASSETS + 4] = struct.pack(">I", len(bank))
    rom[ASSETS + 16:ASSETS + 16 + len(bank)] = bank
    rom[0x40:0x40 + len(boot)] = boot
    if not donor:
        rom[0xFF0:0xFF8] = struct.pack(">II", 0x1000, (len(image) + 7) & ~7)
    # sanity: no other ELF magic before ours (libdragon stage 2 scans for the first one)
    first = rom.find(b'\x7fELF', 0x1000)
    if first != elf_off: raise SystemExit("unexpected ELF magic at 0x%x" % first)
    c1, c2 = cic6102_checksum(rom)
    rom[0x10:0x18] = struct.pack(">II", c1, c2)
    open(out, "wb").write(rom)
    return elf_off, size

if __name__ == "__main__":
    a = sys.argv[1:]
    donor = None; name = "MILKDROP64"
    if "--donor" in a:
        i = a.index("--donor"); donor = open(a[i + 1], "rb").read(); del a[i:i + 2]
    if "--name" in a:
        i = a.index("--name"); name = a[i + 1]; del a[i:i + 2]
    out, imgp, elfp, stubp, bankp = a
    eo, sz = build(out, open(imgp, "rb").read(), open(elfp, "rb").read(), open(stubp, "rb").read(), open(bankp, "rb").read(), donor, name)
    print("rom: %s  %d KB  elf@0x%x  boot=%s" % (out, sz // 1024, eo, "donor" if donor else "stub"))
