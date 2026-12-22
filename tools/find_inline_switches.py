"""Find absolute-address jump tables that XenonAnalyse misses and print them as
XenonRecomp [[switch]] entries.

The pattern is the compiler's word-table switch:

    cmplwi crN, rX, K        (somewhere earlier, guarding the index)
    bgt    crN, default
    lis    r12, HI           <- "base" of the switch for XenonRecomp
    addi   r12, r12, LO
    rlwinm r0, rX, 2, 0, 29
    lwzx   r0, r12, r0
    mtctr  r0
    bctr
    .long  case0, case1, ... (often right after the bctr)

If such a table is left out, its case labels look like code pointers and get
recompiled as separate functions, which then run without the owner's epilogue
and leave the stack pointer unbalanced.

Usage: python tools/find_inline_switches.py <image.bin> <switch_tables.toml...>
"""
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


def main():
    img = open(sys.argv[1], "rb").read()
    TEXT_LO, TEXT_HI = text_range(img)
    known = set()
    for p in sys.argv[2:]:
        known |= set(int(x, 16) for x in re.findall(r"base = 0x([0-9A-Fa-f]+)", open(p).read()))

    def word(a):
        return struct.unpack_from(">I", img, a - BASE)[0]

    def sext16(v):
        return v - 0x10000 if v & 0x8000 else v

    out = []
    for b in range(TEXT_LO + 20, TEXT_HI, 4):
        if word(b) != 0x4E800420 or word(b - 4) != 0x7C0903A6 or word(b - 8) != 0x7C0C002E:
            continue
        rl, addi, lis = word(b - 12), word(b - 16), word(b - 20)
        # rlwinm r0,rX,2,0,29 ; addi r12,r12,LO ; lis r12,HI
        if rl & 0xFC1FFFFF != 0x5400103A or addi >> 16 != 0x398C or lis >> 16 != 0x3D80:
            continue
        rx = (rl >> 21) & 31
        start = b - 20
        if start in known:
            continue
        table = ((lis & 0xFFFF) << 16) + sext16(addi & 0xFFFF)
        table &= 0xFFFFFFFF
        # Find the guarding "bgt crN" and "cmplwi crN,rX,K" above the sequence.
        count = default = None
        for back in range(1, 48):
            a = start - back * 4
            w = word(a)
            if w >> 26 == 16 and (w >> 21) & 31 == 12 and ((w >> 16) & 31) % 4 == 1 and default is None:
                crf = ((w >> 16) & 31) // 4
                default = (a + sext16(w & 0xFFFC)) & 0xFFFFFFFF
                for back2 in range(1, 48):
                    c = word(a - back2 * 4)
                    if c >> 26 == 10 and (c >> 23) & 7 == crf and (c >> 16) & 31 == rx and not (c >> 21) & 1:
                        count = (c & 0xFFFF) + 1
                        break
                break
        if count is None and table == b + 4:
            # No bounds check (the index is known to be in range): the table is
            # the run of forward code addresses right after the bctr.
            count = 0
            while count < 512:
                v = word(table + count * 4)
                if not (b < v < b + 0x4000 and v % 4 == 0):
                    break
                count += 1
            if count:
                default = word(table)  # unreachable without a bounds check
        if count is None or not (1 <= count <= 512):
            print(f"# skipped {start:08X}: no bounds check found", file=sys.stderr)
            continue
        labels = [word(table + i * 4) for i in range(count)]
        if not all(TEXT_LO <= l < TEXT_HI and l % 4 == 0 for l in labels):
            print(f"# skipped {start:08X}: table {table:08X} has non-code entries", file=sys.stderr)
            continue
        out.append(f"[[switch]]\nbase = 0x{start:08X}\nr = {rx}\ndefault = 0x{default:08X}\nlabels = [\n"
                   + "".join(f"    0x{l:08X},\n" for l in labels) + "]\n")
    print(f"# {len(out)} word-table switches found by tools/find_inline_switches.py\n")
    print("\n".join(out))


if __name__ == "__main__":
    main()
