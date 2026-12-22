"""Find function entry points XenonAnalyse misses: code addresses stored in
data (vtables, callback tables) or in pointer tables embedded in .text, that
are not function starts and not switch-table labels. An address counts only
if the word before it ends code (blr, bctr, b, padding) or is itself a code
pointer (the end of an embedded table). An address inside a .pdata function
never does: those have exact bounds, so it is a constant that only looks like an
address (827E0000, a mask) or an exception handler's landing pad. Analysing one as
an entry sent XenonRecomp into a runaway (over 5 GB, no end).

Usage: python tools/find_code_pointers.py [--skip-reloc] <image.bin> <ppc_func_mapping.cpp> <switch tables...>
Prints one hex address per line.

--skip-reloc leaves out words in .reloc (relocation data that only looks like
code addresses). tools/recomp.py uses it.
"""
import bisect
import re
import struct
import sys

BASE = 0x82000000


def text_range(img):
    """(.text start, end) from the image's PE section table."""
    o = struct.unpack_from("<I", img, 0x3C)[0]
    count, opt = struct.unpack_from("<H", img, o + 6)[0], struct.unpack_from("<H", img, o + 20)[0]
    for i in range(count):
        e = o + 24 + opt + i * 40
        if img[e:e + 5] == b".text":
            size, va = struct.unpack_from("<II", img, e + 8)
            return BASE + va, BASE + va + size
    raise SystemExit("no .text section")


def section_range(img, name):
    o = struct.unpack_from("<I", img, 0x3C)[0]
    count, opt = struct.unpack_from("<H", img, o + 6)[0], struct.unpack_from("<H", img, o + 20)[0]
    for i in range(count):
        e = o + 24 + opt + i * 40
        if img[e:e + 8].rstrip(b"\0") == name.encode():
            size, va = struct.unpack_from("<II", img, e + 8)
            return BASE + va, BASE + va + size
    return 0, 0


def main():
    args = sys.argv[1:]
    skip_reloc = "--skip-reloc" in args
    args = [x for x in args if x != "--skip-reloc"]
    img = open(args[0], "rb").read()
    TEXT_LO, TEXT_HI = text_range(img)
    RELOC_LO, RELOC_HI = section_range(img, ".reloc") if skip_reloc else (0, 0)
    funcs = set(int(m, 16) for m in re.findall(r"\{ 0x([0-9A-F]+),", open(args[1]).read()))
    labels = set()
    for p in args[2:]:
        labels |= set(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]+)", open(p).read()))

    def word(a):
        return struct.unpack_from(">I", img, a - BASE)[0]

    def code_ptr(v):
        return TEXT_LO <= v < TEXT_HI and v % 4 == 0

    cands = set()
    for a in range(BASE, BASE + len(img) - 3, 4):
        if TEXT_LO <= a < TEXT_HI or RELOC_LO <= a < RELOC_HI:
            continue
        v = word(a)
        if code_ptr(v):
            cands.add(v)
    a = TEXT_LO
    while a < TEXT_HI:
        n = 0
        while a + n * 4 < TEXT_HI and code_ptr(word(a + n * 4)):
            n += 1
        if n >= 2:
            cands.update(word(a + i * 4) for i in range(n))
            a += n * 4
        else:
            a += 4
    PD_LO, PD_HI = section_range(img, ".pdata")
    known = sorted((word(a), word(a) + ((word(a + 4) >> 8) & 0x3FFFFF) * 4) for a in range(PD_LO, PD_HI - 7, 8) if word(a))
    starts = [s for s, _ in known]

    def inside(v):
        i = bisect.bisect_right(starts, v) - 1
        return i >= 0 and v < known[i][1]

    out = []
    for v in sorted(cands - funcs - labels):
        if inside(v):
            continue
        p = word(v - 4)
        if p in (0x4E800020, 0x4E800420, 0) or ((p >> 26) == 18 and not (p & 1)) or code_ptr(p):
            out.append(v)
    print("\n".join(f"0x{v:08X}" for v in out))


if __name__ == "__main__":
    main()
