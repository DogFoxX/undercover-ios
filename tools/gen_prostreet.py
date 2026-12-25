#!/usr/bin/env python3
"""Builds what the ProStreet handling (src/runtime/prostreet) needs of Need for Speed ProStreet, out/prostreet.

  python tools/gen_prostreet.py [--toolchains <toolchain.yml>] [--force] [--out <folder>]

What it reads (none of it is changed):

  prostreet.port of toolchain.yml
      the ProStreet port's project folder (github.com/DogFoxX/prostreet-ios), its IPA built there once: ProStreet's own
      code, recompiled (out/recomp/ppc), its program's image (out/private/tu2/image.bin), and what three mods change, as
      that port has it (src/runtime/mods_data.cpp): NoobSolid26's Handling Overhaul, Silver Racer's Sharp Driving and
      ArdaCsknn's Centered Hood Cam
  prostreet.dlc
      ProStreet's Energizer Pack (the package as downloaded, or a folder it is in): the cars' values and the cameras,
      with the cars that only came as downloads
  game.iso
      Undercover's own values, for the cars that ProStreet hasn't
  recomp/prostreet_handling.json
      which of ProStreet's routines, cars and cameras: addresses and name hashes only

What it makes, all of it from the game, so none of it is to be shared: ps_code*.cpp and .h (ProStreet's chassis,
steering, tyres and engine, renamed ps_*, reading ProStreet's constants at 90000000 instead of 82000000), ps_map.inc,
ps_cars.inc, ps_cam.inc, and prostreet.dat for the app: those constants, and the cars' values, ProStreet's own and as
each mod has them.
"""
import argparse
import bisect
import glob
import hashlib
import json
import os
import re
import struct
import time

import config
import gen_hdui
import tu3

ROOT = config.ROOT
TABLE = os.path.join(ROOT, "recomp", "prostreet_handling.json")
PIECES = 8                                   # (files of code)
DELTA = 0x0E000000                           # ProStreet's image is so much further up
IMAGE, IMAGE_END, CODE_END = 0x82000000, 0x83190000, 0x82B063D4
CODE = 0x82140000


def jenkins(s, c=0xABCDEF00):
    """EA's attribute name hash (Bob Jenkins' lookup2)."""
    k, m = s.encode("latin1"), 0xFFFFFFFF
    a = b = 0x9E3779B9

    def mix(a, b, c):
        for x, y, z in ((13, 8, 13), (12, 16, 5), (3, 10, 15)):
            a = ((a - b - c) & m) ^ (c >> x)
            b = ((b - c - a) & m) ^ ((a << y) & m)
            c = ((c - a - b) & m) ^ (b >> z)
        return a, b, c

    i = 0
    while len(k) - i >= 12:
        x, y, z = struct.unpack("<3I", k[i:i + 12])
        a, b, c = mix((a + x) & m, (b + y) & m, (c + z) & m)
        i += 12
    c = (c + len(k)) & m
    for j, ch in enumerate(k[i:]):
        if j < 4:
            a = (a + (ch << 8 * j)) & m
        elif j < 8:
            b = (b + (ch << 8 * (j - 4))) & m
        else:
            c = (c + (ch << 8 * (j - 7))) & m
    return mix(a, b, c)[2]


# ---- the attribute databases ----

class Database:
    """A game's ATTRIBUTES.BIN (VPAK): classes[class][field] = (type, offset in the layout, size, how many, flags), and
    get(): a record's value or its parent's, one entry an element: its bytes, or (bytes, ((where, what), ...)) where
    those have pointers."""
    CLASS, RECORD, TEXT = 0x5E970CBC, 0x8E112EB7, 0xA3F0C234
    CURVES = (0xB2D362A1, 0x9DF6FF3B, 0xC97ED338, 0x414C4280)

    def __init__(self, d):
        if d[:4] != b"VPAK":
            raise SystemExit("not an attribute database")
        self.classes, self.records, self.values = {}, {}, {}
        vaults = []
        for i in range(struct.unpack_from("<I", d, 4)[0]):
            _, bs, vs, bo, vo = struct.unpack_from("<5I", d, 16 + i * 20)
            vaults.append(self.vault(d[bo:bo + bs], d[vo:vo + vs]))
        for v in vaults:
            self.collections(*v)

    def vault(self, b, v):
        chunks, o = {}, 0
        while o + 8 <= len(v):
            size = struct.unpack_from(">I", v, o + 4)[0]
            if size < 8:
                break
            chunks[v[o:o + 4]] = (o, size)
            o += size
        own, data, now = {}, {}, 0  # pointers in the vault itself and in its data
        o, size = chunks[b"PtrN"]
        for q in range(o + 8, o + size - 11, 12):
            at, kind, index, to = struct.unpack_from(">IHHI", v, q)
            if kind == 0:
                break
            if kind == 2:
                now = index
            elif kind == 3:
                (own if now == 0 else data)[at] = (index, to)
        o = chunks[b"ExpN"][0]
        exports = [struct.unpack_from(">4I", v, o + 12 + q * 16) for q in range(struct.unpack_from(">I", v, o + 8)[0])]
        for _, kind, _, at in exports:
            if kind != self.CLASS:
                continue
            c, _, n = struct.unpack_from(">3I", v, at)
            src = next((own[at + x] for x in range(12, 32, 4) if at + x in own), None)
            if src:
                t, fields = (b if src[0] == 1 else v), {}
                for j in range(n):
                    f, kind_, off, size, most, flags, _ = struct.unpack_from(">IIHHHBB", t, src[1] + j * 16)
                    fields[f] = (kind_, off, size, most, flags)
                self.classes.setdefault(c, fields)
        return b, v, own, data, exports

    def collections(self, b, v, own, data, exports):
        starts = sorted({to for p in (own, data) for i, to in p.values() if i == 1} | {len(b)})

        def piece(to):
            return b[to:starts[bisect.bisect_right(starts, to)]] if to < len(b) else b""

        def element(at, kind, size):
            def far(x, to):  # (a curve's points may be shared with another's: as many as it says)
                z = piece(to)
                n = struct.unpack_from(">I", b[at:at + size], x + 4)[0] * 4 if kind in self.CURVES and x + 8 <= size else 0
                return b[to:to + n] if len(z) < n < 256 and to + n <= len(b) else z
            p = [(x, far(x, data[at + x][1]) if data[at + x][0] == 1 else None) for x in range(0, size, 4) if at + x in data]
            return (b[at:at + size], tuple(p)) if p else b[at:at + size]

        def read(at, d):
            kind, _, size, _, flags = d
            if not flags & 1:
                return [element(at, kind, size)]
            n = struct.unpack_from(">H", b, at + 2)[0]
            at += (struct.unpack_from(">H", b, at + 6)[0] >> 15) * 8  # (vectors: 8 bytes of padding)
            return [element(at + 8 + j * size, kind, size) for j in range(n)]

        for _, kind, _, at in exports:
            if kind != self.RECORD:
                continue
            k, c, parent, _, _, n = struct.unpack_from(">6I", v, at)
            nt, nr = struct.unpack_from(">HH", v, at + 24)
            fields = self.classes.get(c, {})
            self.records[(c, k)] = parent
            layout = own.get(at + 28, (0, None))[1]
            if layout is not None:
                for f, d in fields.items():
                    if d[4] & 2:
                        self.values[(c, k, f)] = read(layout + d[1], d)
            for q in range(n):
                e = at + 32 + nr * 4 + q * 12
                f = struct.unpack_from(">I", v, e)[0]
                d = fields.get(f)
                if d is None:
                    continue
                to = own.get(e + 4)
                text = d[0] == self.TEXT and not d[4] & 1
                self.values[(c, k, f)] = None if text else [v[e + 4:e + 8]] if to is None else read(to[1], d)

    def get(self, c, k, f):
        while k:
            if (c, k, f) in self.values:
                return self.values[(c, k, f)]
            k = self.records.get((c, k))
        return None


def raw(e):
    return e if isinstance(e, bytes) else e[0]


def lzx(data, at, want, window=17):
    """XMemCompress' LZX: `want` bytes, in frames of 32 KB with each frame's packed size before it."""
    slots = window * 2
    extra = [max(0, min(17, i // 2 - 1)) for i in range(slots)]
    base = [0]
    for e in extra[:-1]:
        base.append(base[-1] + (1 << e))
    out, repeat = bytearray(), [1, 1, 1]
    lens, lengths = [0] * (256 + slots * 8), [0] * 249
    kind = left = 0
    main = second = aligned = None
    first = True

    def table(ls):
        """{code, with a 1 before it: symbol}"""
        t, code = {}, 0
        for n in range(1, 17):
            for s, x in enumerate(ls):
                if x == n:
                    t[(1 << n) | code] = s
                    code += 1
            code <<= 1
        return t

    while len(out) < want:
        packed, size, at = (data[at] << 8 | data[at + 1], 0x8000, at + 2)
        if packed >> 8 == 0xFF:
            size, packed, at = (packed & 255) << 8 | data[at], data[at + 1] << 8 | data[at + 2], at + 3
        if not packed:
            break
        frame = data[at:at + packed]
        at += packed
        frame += bytes(len(frame) & 1)
        words = bytearray(len(frame))
        words[0::2], words[1::2] = frame[1::2], frame[0::2]
        bits, pos, total = int.from_bytes(words, "big"), 0, len(words) * 8

        def take(n):
            nonlocal pos
            pos += n
            return (bits >> (total - pos)) & ((1 << n) - 1) if pos <= total else ((bits << (pos - total)) & ((1 << n) - 1))

        def symbol(t):
            c = 1
            while c not in t:
                c = c << 1 | take(1)
                if c >> 17:
                    raise ValueError("bad code")
            return t[c]

        def read_lengths(ls, a, b):
            pre = table([take(4) for _ in range(20)])
            while a < b:
                s = symbol(pre)
                if s == 17 or s == 18:
                    n = take(4) + 4 if s == 17 else take(5) + 20
                    ls[a:a + n] = [0] * n
                elif s == 19:
                    n = take(1) + 4
                    ls[a:a + n] = [(ls[a] - symbol(pre)) % 17] * n
                else:
                    ls[a], n = (ls[a] - s) % 17, 1
                a += n
        if first:
            if take(1):
                raise ValueError("x86 calls")
            first = False
        end = min(len(out) + size, want)
        while len(out) < end:
            if not left:
                kind, left = take(3), take(24)
                if kind == 2:
                    aligned = table([take(3) for _ in range(8)])
                if kind in (1, 2):
                    read_lengths(lens, 0, 256)
                    read_lengths(lens, 256, len(lens))
                    main = table(lens)
                    read_lengths(lengths, 0, 249)
                    second = table(lengths)
                elif kind == 3:
                    raise ValueError("stored")
                else:
                    raise ValueError("bad block")
            s = symbol(main)
            if s < 256:
                out.append(s)
                left -= 1
                continue
            s -= 256
            n, slot = s & 7, s >> 3
            if n == 7:
                n += symbol(second)
            n += 2
            if slot < 3:
                far = repeat[slot]
                repeat[slot], repeat[0] = repeat[0], far
            else:
                e = extra[slot]
                if kind == 2 and e >= 3:
                    far = base[slot] - 2 + (take(e - 3) << 3) + symbol(aligned)
                else:
                    far = base[slot] - 2 + take(e)
                repeat = [far, repeat[0], repeat[1]]
            p = len(out) - far
            if p < 0:
                raise ValueError("before the start")
            left -= n
            if far >= n:
                out += out[p:p + n]
            else:
                out += (out[p:] * (n // far + 1))[:n]
    return bytes(out)


def unpacked(d, at, size):
    """A part of an archive that the console's tools packed (XCTD): pieces of 128 KB, each of which unpacks to as much
    as the table at 16 says."""
    if d[:4] != bytes.fromhex("0FF512ED"):
        return d[at:at + size]
    n = (len(d) + 0x1FFFF) >> 17
    out, start = b"", 0
    for i, long in enumerate(struct.unpack_from(f">{n}I", d, 16)):
        if start + long > at and start < at + size:
            out += lzx(d, i << 17 if i else 16 + 4 * n, long)[max(0, at - start):at + size - start]
        start += long
    return out


def package_file(path, name):
    """A file of a download (STFS) that keeps its files in archives beside a ZDIRE.BIN."""
    with open(path, "rb") as f:
        files = tu3.stfs_files(f.read())
    z = files.get("ZDIRE.BIN", b"")
    want = gen_hdui.name_hash(name)
    for i in range(0, len(z) // 24 * 24, 24):
        e = struct.unpack_from("<6I", z, i)
        if e[0] == want:
            archives = re.findall(r"\w+\.BIN", files["NAMES.HOO"].decode("latin1").upper())
            archive = files.get(archives[e[1]]) if e[1] < len(archives) else None
            if archive:
                return unpacked(archive, e[2] * 2048, e[4])
    return None


def find_pack(path):
    """The Energizer Pack: the biggest package there (ProStreet's other packs are a list of a few KB each)."""
    files = [path] if os.path.isfile(path) else [os.path.join(r, f) for r, _, fs in os.walk(path) for f in fs]
    for f in sorted(files, key=os.path.getsize, reverse=True):
        with open(f, "rb") as h:
            if h.read(4) in (b"LIVE", b"PIRS", b"CON "):
                return f
    raise SystemExit(f"{path} ('prostreet.dlc' in the toolchain file) has no package in it")


# ---- ProStreet's code ----

class Image:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.b = f.read()

    def word(self, a):
        return struct.unpack_from(">I", self.b, a - IMAGE)[0]

    def page(self, a):
        return self.b[a - IMAGE:a - IMAGE + 4096].ljust(4096, b"\0")


def routines(ppc, wanted):
    """{address: its C++} of the recompiled routines."""
    out = {}
    for path in glob.glob(os.path.join(ppc, "ppc_recomp.*.cpp")):
        with open(path) as f:
            for part in f.read().split("PPC_FUNC_IMPL(__imp__sub_")[1:]:
                a = int(part[:8], 16)
                if a in wanted:
                    out[a] = part[part.index("{\n") + 2:part.index("\n}\n")]
    return out


def addresses(image, a, body):
    """Which `lis` of a routine make an address of the image (by the instruction's index), and those addresses."""
    ins = re.findall(r"^\t// (.*)$", body, re.M)
    words = [image.word(a + 4 * i) for i in range(len(ins))]
    where, made = set(), set()
    for i, w in enumerate(words):
        if w >> 26 != 15 or (w >> 16) & 31 or not IMAGE >> 16 <= w & 0xFFFF <= (IMAGE_END >> 16) + 1:
            continue
        if not ins[i].startswith("lis"):
            raise SystemExit(f"{a:08X}: the recompiled code isn't of this image (build the ProStreet port again)")
        hi, d, constant = w & 0xFFFF, (w >> 21) & 31, False
        for v in words[i + 1:]:
            op, rd, ra, x = v >> 26, (v >> 21) & 31, (v >> 16) & 31, (v >> 1) & 0x3FF
            low = ((v & 0xFFFF) ^ 0x8000) - 0x8000
            if op == 24 and rd == d:  # (ori: a number, not an address)
                constant = True
                break
            if (op == 14 or 32 <= op <= 55) and ra == d:
                made.add((hi << 16) + low)
            if op in (14, 15, 32, 34, 40, 42) and rd == d or op == 31 and x in (266, 40, 235, 23, 87, 279) and rd == d:
                break
            if (op == 31 and x in (444, 28, 24, 536) or op in (20, 21, 24, 28)) and ra == d and rd != d:
                break
        if not constant:
            where.add(i)
    return where, made


CALL = re.compile(r"\bsub_([0-9A-F]{8})\(ctx, base\)")
LIS = re.compile(r"\tctx\.r(\d+)\.s64 = (-?\d+);$")


def moved(body, where):
    """A routine that reads ProStreet's constants where they are here, and calls the other ps_ routines."""
    lines, k, fix = [], -1, False
    for line in body.split("\n"):
        if line.startswith("\t// "):
            k += 1
            fix = k in where
            continue
        if fix:
            m = LIS.match(line)
            if not m:
                raise SystemExit(f"unexpected code after a lis: {line}")
            line, fix = f"\tctx.r{m[1]}.s64 = {int(m[2]) + DELTA};", False
        lines.append(line)
    return CALL.sub(r"ps_\1(ctx, base)", "\n".join(lines)).replace("PPC_CALL_INDIRECT_FUNC(", "PS_CALL(")


def make_code(image, ppc, table, out):
    wanted, answered = ({int(x, 16) for x in table[n]} for n in ("routines", "answered"))
    code = routines(ppc, wanted)
    if missing := wanted - set(code):
        raise SystemExit(f"{ppc} lacks {len(missing)} of ProStreet's routines ({min(missing):08X}): build the ProStreet port again")
    data, pieces, sizes = set(), [[] for _ in range(PIECES)], [0] * PIECES
    for a in sorted(code, key=lambda x: (-len(code[x]), x)):
        where, made = addresses(image, a, code[a])
        data |= made
        text = moved(code[a], where)
        for t in CALL.findall(code[a]):
            if int(t, 16) not in wanted | answered and not 0x82A4A840 <= int(t, 16) < 0x82A4B000:
                raise SystemExit(f"{a:08X} calls {t}, which recomp/prostreet_handling.json doesn't know")
        i = sizes.index(min(sizes))
        sizes[i] += len(text)
        pieces[i].append(f"PPC_FUNC(ps_{a:08X}) {{\n{text}\n}}\n")
    note = "// Made by tools/gen_prostreet.py from ProStreet's own program. Not to be shared.\n"
    everything = sorted(wanted) + sorted(answered)
    write(out, "ps_code.h", note + "#pragma once\n" + "".join(f"PPC_FUNC(ps_{a:08X});\n" for a in everything))
    write(out, "ps_map.inc", "".join(f"{{0x{a:08X}, ps_{a:08X}}},\n" for a in everything))
    for i, p in enumerate(pieces):
        write(out, f"ps_code_{i}.cpp", note + '#include "ps_glue.h"\n#include "ps_code.h"\n' + "\n".join(p))
    pages = sorted({p & ~0xFFF for a in data if IMAGE <= a < IMAGE_END for p in (a, a + 0x800)})
    return struct.pack("<I", len(pages)) + b"".join(struct.pack("<I", p + DELTA) + image.page(p) for p in pages)


# ---- the cars ----

class Cars:
    """The records as src/runtime/prostreet reads them: a layout, the fields outside it, and what both point to."""
    # A car that ProStreet hasn't takes a like one's values, but these are its own, from Undercover.
    OWN = ("MASS", "TORQUE", "GEAR_RATIO", "FINAL_GEAR", "RED_LINE", "MAX_RPM", "IDLE", "FLYWHEEL_MASS", "SPEED_LIMITER", "TORQUE_SPLIT")
    POLICE = OWN + ("LOW_BOOST", "HIGH_BOOST")

    def __init__(self, ps, uc):
        self.ps, self.uc, self.blob, self.out = ps, uc, bytearray(), []

    def put(self, b):
        self.blob += bytes(-len(self.blob) % 4)
        self.blob += b
        return len(self.blob) - len(b)

    def own(self, record, names=OWN):
        c, k, o = jenkins("car_tuning"), jenkins(record), {}
        for name in names:
            e = self.uc.get(c, k, jenkins(name))
            if e is None:
                continue
            if name == "TORQUE":  # (its curves have one word more)
                b, p = e[0]
                e = [(b[:16] + b[20:48], tuple((x - 4, y) for x, y in p))]
            o[jenkins(name)] = e[:9] if name == "GEAR_RATIO" else e
        return o

    def add(self, c, k, name, own=None, ps=None, as_=None):
        """A record of ProStreet's; ps: another version of its database; as_: the class it is written down as."""
        ps = ps or self.ps
        fields = ps.classes[c]
        size = max([o + (8 if g == 7 else 0) + s * (n if n < 1000 else 1) for _, o, s, n, g in fields.values() if g & 2] or [4])
        layout, relocs, loose = bytearray((size + 15) & ~15), [], []
        for f, (_, offset, size, most, flags) in fields.items():
            value = (own or {}).get(f) or ps.get(c, k, f)
            if value is None:
                continue
            data, far = bytearray(), []
            for x in value:
                if len(raw(x)) != size:
                    break
                if not isinstance(x, bytes):
                    far += [(len(data) + at, self.put(what)) for at, what in x[1] if what is not None]
                data += raw(x)
            if flags == 6:
                layout[offset:offset + len(data)] = data
                relocs += [(offset + a, o) for a, o in far]
            elif flags == 7:
                layout[offset:offset + 8] = struct.pack(">4H", most, len(data) // size, size, 0)
                layout[offset + 8:offset + 8 + len(data)] = data
            else:
                loose.append((f, len(data) // size, size, bytes(data), far))
        name = name.encode()
        o = struct.pack("<6I", as_ or c, k, len(layout), len(relocs), len(loose), len(name)) + name + bytes(-len(name) % 4) + layout
        o += b"".join(struct.pack("<2I", *r) for r in relocs)
        for f, n, size, data, far in loose:
            o += struct.pack("<4I", f, n, size, len(far)) + data + bytes(-len(data) % 4) + b"".join(struct.pack("<2I", *r) for r in far)
        self.out.append(o)

    def bytes(self):
        return struct.pack("<2I", len(self.out), len(self.blob)) + bytes(self.blob) + bytes(-len(self.blob) % 4) + b"".join(self.out)


def add_cars(cars, table, key=lambda k: k, ps=None):
    """Each car's stock and best values; key: what a mod calls a record of ProStreet's."""
    c = jenkins("vehicle")
    for car, _, near, stock, tuned, _, _ in table["cars"]:
        for i, k in enumerate((stock, tuned)):  # (<car>/0 as it leaves the shop, <car>/1 with the best parts)
            cars.add(c, key(int(k, 16)), f"{car}/{i}", cars.own(car + ("_highend" if i else "_track")) if near else None, ps)
    # The police's own records: a car's best values, with their own mass, engine and gears.
    for record, donor in table["police"]:
        tuned = next(x[4] for x in table["cars"] if x[0] == donor)
        for i in range(2):
            cars.add(c, key(int(tuned, 16)), f"{record}/{i}", cars.own(record, Cars.POLICE), ps)


def make_cars(ps, uc, table, out, port):
    cars = Cars(ps, uc)
    add_cars(cars, table)
    for c in (int(x, 16) for x in table["classes"]):
        for cc, k in ps.records:
            if cc == c:
                cars.add(c, k, f"{k:08X}")
    police = [(r, next(x[1] for x in table["cars"] if x[0] == d), 1) for r, d in table["police"]]  # (first: a name is found by its start)
    write(out, "ps_cars.inc", "".join(f'{{"{x[0]}", "{x[1]}", {"true" if x[2] else "false"}}},\n' for x in police + table["cars"]))
    # Then the same cars as the mods have them, a part of the file for each: its name, its length, its records.
    data = cars.bytes()
    names = ("NoobHandling", "NoobFastShift", "NoobGripGame", "NoobAiHard", "NoobAiExtreme", "NoobDamageHardcore", "SharpDriving")
    tables = {n: mod_table(port, n) for n in names}
    for name, parts in (("noob", ["NoobHandling"]), ("noob-fast", ["NoobHandling", "NoobFastShift"]), ("sharp", ["SharpDriving"])):
        mod = Modded(ps, [tables[p] for p in parts])
        cars = Cars(ps, uc)
        add_cars(cars, table, mod.now, mod)
        # Noob's other choices: the roads' grip (and as the game has it, under the class after it), its two levels for
        # opponents (the same), and Hardcore damage (under the class after the game's).
        for c, choice, further in (("simsurface", "NoobHandling", 0), ("simsurface", "NoobGripGame", 1), ("performancematch", "NoobAiHard", 0),
                                   ("performancematch", "NoobAiExtreme", 1), ("physicsdamage", "NoobDamageHardcore", 1)) if name != "sharp" else ():
            d, c = Modded(ps, [tables["NoobHandling"], tables[choice]] if choice != "NoobHandling" else [tables[choice]]), jenkins(c)
            for cc, k in ps.records:
                if cc == c:
                    cars.add(c, k, f"{k:08X}", None, d, c + further)
        b = cars.bytes()
        data += name.encode().ljust(16, b"\0") + struct.pack("<I", len(b)) + b
    return data


# ---- the mods ----

def mods_data(port):
    return os.path.join(port, "src", "runtime", "mods_data.cpp")


def mod_table(port, name):
    """A mod's changes, as ../prostreet-ios keeps them (its tools/gen_mods.py says how)."""
    if not os.path.exists(mods_data(port)):
        raise SystemExit(f"{mods_data(port)} is missing: the ProStreet port's source is needed as well")
    text = open(mods_data(port), encoding="utf-8").read().split(f"k{name}Data[] = {{")
    if len(text) != 2:
        raise SystemExit(f"{mods_data(port)} has no {name}")
    return [int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]+", text[1].split("};")[0])]


class Modded:
    """ProStreet's database with mods' tables put in, the way that port's src/runtime/mods.cpp does it."""
    REFERENCE = 0x2B936EB7  # (a field's type: class, record, 0)

    def __init__(self, ps, tables):
        self.classes, self.records, self.values = ps.classes, dict(ps.records), dict(ps.values)
        self.old, self.missed, self.renamed = ps, 0, {}
        self.fields = {}
        for c, k, f in self.values:
            self.fields.setdefault((c, k), set()).add(f)
        for t in tables:
            self.apply(t)
        for (c, k, f), v in list(self.values.items()):  # (what still goes by an old name)
            if v and self.classes[c][f][0] == self.REFERENCE:
                for i, e in enumerate(v):
                    to = self.renamed.get(struct.unpack_from(">2I", raw(e)))
                    if to and struct.unpack_from(">2I", raw(e)) not in self.records and (struct.unpack_from(">I", raw(e))[0], to) in self.records:
                        self.set(c, k, f, i, 4, 4, to)

    def get(self, c, k, f):
        return Database.get(self, c, k, f)

    def apply(self, w):
        i, node = 0, None
        while i < len(w):
            op = w[i] >> 24
            if op == 1:
                node, i = (w[i + 1], w[i + 2]), i + 3
            elif op == 2:
                n, first = w[i + 2] & 0xFFFF, w[i + 2] >> 16
                for q in range(n):
                    self.missed += not self.set(*node, w[i + 1], first + q, w[i] & 0xFFFF, w[i] >> 16 & 0xFF, w[i + 3 + q])
                i += 3 + n
            elif op == 3:
                self.copy(*w[i + 1:i + 5])
                i += 6
            elif op == 4:
                self.rename(*w[i + 1:i + 4])
                i += 5
            elif op == 5:
                self.delete(*w[i + 1:i + 3])
                i += 3
            elif op in (6, 7):
                self.size(*node, w[i + 1], w[i + 2], op == 7)
                i += 3
            elif op == 8:  # (a part of a car's list of body parts: nothing here)
                i += 6
            else:
                raise SystemExit("a mod's table can't be read")

    def set(self, c, k, f, index, at, size, value):
        v = self.values.get((c, k, f))
        if (c, k) not in self.records or not v or index >= len(v) or at + size > len(raw(v[index])):
            return False
        b = bytearray(raw(v[index]))
        b[at:at + size] = (value & (1 << 8 * size) - 1).to_bytes(size, "big")
        v = list(v)
        v[index] = bytes(b) if isinstance(v[index], bytes) else (bytes(b), v[index][1])
        self.values[(c, k, f)] = v
        return True

    def size(self, c, k, f, count, new):
        d, v = self.classes.get(c, {}).get(f), self.values.get((c, k, f))
        if (c, k) not in self.records or not d or (v is not None) == new:
            return
        self.values[(c, k, f)] = (v or [])[:count] + [bytes(d[2])] * (count - len(v or [])) if d[4] & 1 or not new else [bytes(d[2])]
        self.fields.setdefault((c, k), set()).add(f)

    def copy(self, c, source, parent, k):
        if (c, source) not in self.records or (c, k) in self.records or (c, parent) not in self.records:
            return
        self.records[(c, k)] = parent
        self.fields[(c, k)] = set(self.fields.get((c, source), ()))
        for f in self.fields[(c, k)]:
            self.values[(c, k, f)] = self.values[(c, source, f)]

    def drop(self, c, k):
        del self.records[(c, k)]
        return {f: self.values.pop((c, k, f)) for f in self.fields.pop((c, k), ())}

    def rename(self, c, k, to):
        if (c, k) not in self.records or (c, to) in self.records:
            return
        parent = self.records[(c, k)]
        for f, v in self.drop(c, k).items():
            self.values[(c, to, f)] = v
            self.fields.setdefault((c, to), set()).add(f)
        self.records[(c, to)], self.renamed[(c, k)] = parent, to
        for (cc, kk), p in self.records.items():
            if cc == c and p == k:
                self.records[(cc, kk)] = to

    def delete(self, c, k):
        if (c, k) in self.records:
            for kk in [kk for (cc, kk), p in self.records.items() if cc == c and p == k and kk != k]:
                self.delete(c, kk)
            self.drop(c, k)

    def now(self, k):
        """What the cars use in place of this record of their values."""
        car, c = jenkins("pvehicle"), jenkins("vehicle")
        for (cc, p, f), v in self.old.values.items():
            if cc == car and f == c and v:
                was, new = ([struct.unpack_from(">I", raw(e), 4)[0] for e in d.values.get((car, p, f)) or []] for d in (self.old, self))
                left = [x for x in new if (c, x) in self.records]
                if k in was and left:
                    to = next((x for w, x in zip(was, new) if w == k and x in left), None)
                    # (Noob's overhaul has only the 997 Turbo's racing setups left: its first for the stock car, the other for the best)
                    return to or left[0 if k == was[0] else -1]
        raise SystemExit(f"a mod has nothing for ProStreet's {k:08X}")


# ---- the cameras ----

def number(x):
    s = f"{x:.9g}"
    return s + ("f" if "." in s or "e" in s else ".f")


def hood_mod(port):
    """ArdaCsknn's Centered Hood Cam as ../prostreet-ios applies it: {record: {(table's name hash, byte in its row): number}}."""
    w = mod_table(port, "HoodCam")
    mod, i, record = {}, 0, None
    while i < len(w):
        if w[i] >> 24 == 1:  # a record: class, name
            record, i = mod.setdefault(w[i + 2], {}), i + 3
        else:  # numbers: kind and offset, field, which row and how many
            n = w[i + 2] & 0xFFFF
            for k in range(n):
                if not w[i + 2] >> 16:
                    record[(w[i + 1], (w[i] & 0xFFFF) + 4 * k)] = struct.unpack(">f", struct.pack(">I", w[i + 3 + k]))[0]
            i += 3 + n
    return mod


def make_cameras(ps, uc, table, out, port):
    camera = jenkins("camera")
    views = [(int(k, 16), int(k, 16), v) for v, k in table["views"]]
    views += [(int(x[5], 16), int(x[6], 16), "hood of " + x[0]) for x in table["cars"] if x[5]]
    rows, numbers, switches, curves, hoods, mod = [], [], [], [], [], hood_mod(port)

    def one(b):
        return struct.unpack(">f", raw(b))[0]

    for mine, theirs, label in views:
        for f in ("Fov", "Position", "Height", "Pitch", "Tilt"):
            fixed = [mod.get(theirs, {}).get((jenkins(f), 4 + 4 * k)) for k in range(6)]
            for q, e in enumerate(ps.get(camera, theirs, jenkins(f)) or []):
                by, *v = struct.unpack(">I6f", raw(e))
                rows.append(f'{{0x{mine:08X}, "{f}", {by}, {", ".join(map(number, v))}}},  // {label}')
                if any(x is not None for x in fixed):  # (the mod changes the first row)
                    v = [b if x is None or q else x for x, b in zip(fixed, v)]
                    hoods.append(f'{{0x{mine:08X}, "{f}", {by}, {", ".join(map(number, v))}}},  // {label}')
        for f in ("LatOffset", "FovDuration"):
            a, b = (one(d.get(camera, k, jenkins(f))[0]) for d, k in ((ps, theirs), (uc, mine)))
            if a != b or (f == "LatOffset" and a):  # (Centered Hood Cam makes these 0)
                numbers.append(f"{{0x{camera:08X}, 0x{mine:08X}, 0x{jenkins(f):08X}, {number(a)}}},  // {f}, {label}")
    for c, mine, theirs, label in table["effects"]:
        c, mine, theirs = (int(x, 16) for x in (c, mine, theirs))
        for f, (_, _, size, most, _) in ps.classes[c].items():
            a, b = ps.get(c, theirs, f), uc.get(c, mine, f)
            if a is None or b is None or f == jenkins("CollectionName"):
                continue
            where = f"0x{c:08X}, 0x{mine:08X}, 0x{f:08X}"
            if size == 44:  # a curve
                h, points = a[0]
                n = struct.unpack_from(">I", h, 20)[0]
                p = ", ".join("{" + ", ".join(map(number, struct.unpack(f">{n}f", x[:4 * n]))) + "}" for _, x in points)
                curves.append(f"{{{where}, {{{', '.join(map(number, struct.unpack('>5f', h[:20])))}}}, {n}, {{{p}}}}},  // {label}")
            elif size == 4 and most == 1:
                if raw(a[0]) != raw(b[0]):
                    numbers.append(f"{{{where}, {number(one(a[0]))}}},  // {label}")
            elif size == 1 and raw(a[0]) != raw(b[0]):
                switches.append(f"{{{where}, {raw(a[0])[0]}}},  // {label}")
    switches += [f"{{0x{c}, 0x{k}, 0x{jenkins('Enable'):08X}, 0}},  // {label}" for c, k, label in table["off"]]
    parts = (("VIEWS", rows), ("NUMBERS", numbers), ("SWITCHES", switches), ("CURVES", curves), ("HOODS", hoods))
    write(out, "ps_cam.inc", "".join(f"#ifdef {n}\n" + "\n".join(x) + "\n#endif\n" for n, x in parts))


def write(out, name, data):
    path = os.path.join(out, name)
    data = data.encode() if isinstance(data, str) else data
    if not os.path.exists(path) or open(path, "rb").read() != data:  # (what stays the same keeps its time)
        with open(path, "wb") as f:
            f.write(data)


def find(tc):
    """(the recompiled code's folder, the image, the pack, the disc) of a toolchain file, or what is missing."""
    port, pack, iso = tc.path("prostreet.port"), find_pack(tc.path("prostreet.dlc")), tc.path("game.iso")
    ppc, image = os.path.join(port, "out", "recomp", "ppc"), os.path.join(port, "out", "private", "tu2", "image.bin")
    for p in (os.path.join(ppc, "ppc_func_mapping.cpp"), image):
        if not os.path.exists(p):
            raise SystemExit(f"{p} is missing: build the ProStreet port's IPA once ('prostreet.port' in the toolchain file)")
    return ppc, image, pack, iso


def main():
    ap = argparse.ArgumentParser()
    config.add_argument(ap)
    ap.add_argument("--force", action="store_true", help="make it again even if nothing changed")
    ap.add_argument("--out", default=os.path.join(ROOT, "out", "prostreet"))
    a = ap.parse_args()
    tc = config.load(a.toolchains)
    ppc, image, pack, iso = find(tc)
    port = tc.path("prostreet.port")
    sig = [[p, os.path.getsize(p), int(os.path.getmtime(p))] for p in [image, pack, iso, *sorted(glob.glob(os.path.join(ppc, "*.cpp")))]]
    sig += [[p, hashlib.sha1(open(p, "rb").read()).hexdigest()] for p in (TABLE, os.path.abspath(__file__), mods_data(port)) if os.path.exists(p)]
    stamp, dat = os.path.join(a.out, "prostreet.stamp"), os.path.join(a.out, "prostreet.dat")
    if not a.force and os.path.exists(dat) and os.path.exists(stamp) and json.load(open(stamp)) == sig:
        print("ProStreet's part is up to date")
        return
    t = time.time()
    os.makedirs(a.out, exist_ok=True)
    if os.path.exists(stamp):
        os.remove(stamp)
    with open(TABLE) as f:
        table = json.load(f)
    attributes = package_file(pack, "GLOBAL\\ATTRIBUTES.BIN")
    if not attributes:
        raise SystemExit(f"{pack} isn't ProStreet's Energizer Pack: it has no ATTRIBUTES.BIN")
    ps, uc = Database(attributes), Database(gen_hdui.Disc(iso).read("GLOBAL\\ATTRIBUTES.BIN"))
    pages = make_code(Image(image), ppc, table, a.out)
    cars = make_cars(ps, uc, table, a.out, port)
    make_cameras(ps, uc, table, a.out, port)
    write(a.out, "prostreet.dat", b"PSH1" + pages + cars)
    with open(stamp, "w") as f:
        json.dump(sig, f)
    print(f"{len(table['routines'])} routines, {len(table['cars'])} cars, prostreet.dat {(len(pages) + len(cars)) // 1024} KB ({time.time() - t:.0f} s)")


if __name__ == "__main__":
    main()
