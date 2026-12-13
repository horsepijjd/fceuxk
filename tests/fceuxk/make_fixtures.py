#!/usr/bin/env python3
"""Writes the FCEUXK self-test fixture ROMs (same bytes as run_selftest.ps1).

Usage: make_fixtures.py OUTDIR
Creates OUTDIR/fixture.nes, OUTDIR/roms/{fixture.nes, sub/Other Game.nes, not a rom.nes,
single.zip, multi.zip}.
"""
import os
import sys
import zipfile


def fixture(tag):
    # iNES, mapper 1 (MMC1) with battery: 32 KiB PRG, 8 KiB CHR. Reset vector -> $C000: JMP $C000.
    rom = bytearray(16 + 32768 + 8192)
    rom[0:16] = bytes([0x4E, 0x45, 0x53, 0x1A, 2, 1, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0])
    prg = 16
    rom[prg + 0x4000:prg + 0x4003] = bytes([0x4C, 0x00, 0xC0])
    for v in (0x7FFA, 0x7FFC, 0x7FFE):
        rom[prg + v] = 0x00
        rom[prg + v + 1] = 0xC0
    rom[prg + 0x100] = tag  # makes each fixture's hash different
    return bytes(rom)


def main():
    out = sys.argv[1]
    os.makedirs(os.path.join(out, "roms", "sub"), exist_ok=True)
    os.makedirs(os.path.join(out, "movies"), exist_ok=True)
    with open(os.path.join(out, "fixture.nes"), "wb") as f:
        f.write(fixture(1))
    with open(os.path.join(out, "roms", "fixture.nes"), "wb") as f:
        f.write(fixture(1))
    with open(os.path.join(out, "roms", "sub", "Other Game.nes"), "wb") as f:
        f.write(fixture(2))
    with open(os.path.join(out, "roms", "not a rom.nes"), "wb") as f:
        f.write(b"hello")
    with zipfile.ZipFile(os.path.join(out, "roms", "single.zip"), "w") as z:
        z.writestr("Zipped Game.nes", fixture(3))
    with zipfile.ZipFile(os.path.join(out, "roms", "multi.zip"), "w") as z:
        z.writestr("Zipped Game.nes", fixture(3))
        z.writestr("Second.nes", fixture(4))


if __name__ == "__main__":
    main()
