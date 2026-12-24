#!/usr/bin/env python3
"""Builds the HD UI mod's texture packs, out/mods/app/hdui.pak, buttons_xbox.pak and
buttons_ps.pak (read by src/runtime/hd_textures.cpp, put in the app by build_ipa.py).

  python tools/gen_hdui.py [--toolchains <toolchain.yml>] [--force] [--out <folder>]

Needs Pillow (one that writes DXT5 .dds files; 13.0 does). What it reads:

  the mods folder of toolchain.yml
      HD UI (github.com/Gxbbykko/Undercover-HD-User-Interface-Package): its zip, of any
      name, or the folder it unpacks to. Only its pictures are read, nothing of it is run
  game.iso of toolchain.yml
      the names and sizes of the 360's own textures, which the mod's are matched with

Nothing is done when the packs were made from these same files (out/mods/hdui.stamp),
unless --force.

Pack (little-endian): "PSTX", version, entries, 0; per entry (40 bytes) the texture's
name hash, its pack's name hash, width, height, the original's width, height, format (18
DXT1, 19 DXT3, 20 DXT5, 59 alpha only: white with the block's value as alpha), levels,
offset, stored size, unpacked size, 0, 0. The levels' blocks one after another, zlib-compressed.
"""
import argparse
import io
import json
import os
import struct
import time
import zipfile
import zlib
from concurrent.futures import ProcessPoolExecutor

from PIL import Image

import config
from recomp import BASES

ROOT = config.ROOT
STAMP = os.path.join(ROOT, "out", "mods", "hdui.stamp")
PACKS = ("hdui.pak", "buttons_xbox.pak", "buttons_ps.pak")

# The mod's files, by their names in the game. Not used: GLOBAL_APT_FONT_SD (the 360 uses the HD one), and the
# packed copies of others (.lzc, GlobalMemoryFile.bin).
FILES = [*("FRONTEND/" + n + ".BUN" for n in (
    "BOOTFLOWTEXTURES", "CHYRONTEXTURES", "CUSTOMIZATIONTEXTURES", "EAMESSENGERTEXTURES", "ERRORTEXTURES", "FEDIALOGTEXTURES",
    "FRONTB1", "LEADERBOARDTEXTURES", "LOADINGTEXTURES", "LOGOTEXTURES", "ONLINEGAMEROOMTEXTURES", "POSTRACETEXTURES",
    "VINYLTHUMBNAILS", "WMWORLDVIEWTEXTURES", "WORLDMAPTEXTURES")),
    "GLOBAL/DYNTEX.BIN", "GLOBAL/GLOBALA.BUN", "GLOBAL/GLOBALB.BUN", "GLOBAL/GLOBAL_APT_FONT_HD.BUN", "GLOBAL/HUDTEXRACE.BIN",
    "GLOBAL/INGAMEA.BUN", "GLOBAL/NISOVERLAYTEXTURES.BIN", "GLOBAL/UNIQUEBOOTTEXTURES.BIN", "GLOBAL/WMDYNTEX.BIN",
    "LANGUAGES/LANGUAGETEXTURES.BIN", "TRACKS/L8R_MW2/MINI_MAP_MW2.BIN", "TRACKS/L8R_MW2/WORLDMAPDISTRICTVIEW.BIN"]
BUTTONS = {"buttons_xbox.pak": "SCRIPTS/BUTTONS-XBOX.TPK", "buttons_ps.pak": "SCRIPTS/BUTTONS-PLAYSTATION.TPK"}
BUTTON_FILE, BUTTON_PACK = "GLOBAL/GLOBALB.BUN", "GLOBALFRONTENDTEXTURESXENON"  # where the 360 has its own
BUTTON_NAMES = {"A", "B", "X", "Y", "L3", "R3", "LB", "RB", "LT", "RT"}         # (in the buttons' packs only)
SKIP = {"FONT_APT_AQUARIUS_LIGHT"}  # (the menus' titles: yellower in the mod, with faint lines beside the letters)

# The game leaves 65 MiB of memory for all of them: so many times the original's size at most, and no side above this.
MAX_TIMES, MAX_TIMES_LOGO, MAX_SIDE = 4, 2, 1024
DXT = {b"DXT1": 18, b"DXT3": 19, b"DXT5": 20}
DXT_NAMES = {18: "DXT1", 19: "DXT3", 20: "DXT5"}
ALPHA_ONLY = 59


def name_hash(s):
    x = 0xFFFFFFFF
    for c in s.upper().encode("latin1"):
        x = (x * 33 + c) & 0xFFFFFFFF
    return x


# ---- where the files are ----

class Mod:
    """HD UI's download: a zip or a folder. Its files by their names in the game."""

    def __init__(self, path):
        self.path, self.zip = path, None
        if os.path.isdir(path):
            names = [os.path.relpath(os.path.join(r, f), path).replace(os.sep, "/") for r, _, fs in os.walk(path) for f in fs]
        else:
            self.zip = zipfile.ZipFile(path)
            names = self.zip.namelist()
        mark = next((n for n in names if n.upper().endswith(BUTTONS["buttons_xbox.pak"])), None)
        top = mark[:-len(BUTTONS["buttons_xbox.pak"])] if mark else ""  # (it may be in a folder of its own)
        self.names = {n[len(top):].upper(): n for n in names if n.startswith(top)} if mark else {}

    def read(self, name):
        n = self.names[name]
        if self.zip:
            return self.zip.read(n)
        with open(os.path.join(self.path, n), "rb") as f:
            return f.read()


def find_mod(folder):
    """The download in the mods folder, told by what is in it."""
    for n in sorted(os.listdir(folder)):
        p = os.path.join(folder, n)
        if os.path.isdir(p) or zipfile.is_zipfile(p):
            m = Mod(p)
            if m.names:
                missing = [f for f in [*FILES, *BUTTONS.values()] if f not in m.names]
                if missing:
                    raise SystemExit(f"{p} is HD UI, but has no {', '.join(missing)}: is it another version, or not whole?")
                return m
    raise SystemExit(f"HD UI's download isn't in {folder} ('mods' in toolchain.yml): see docs/BUILD.md, or take 'mods' out of "
                     "toolchain.yml to build the app without HD UI")


class Disc:
    """The game's files by name: NFS/ZDIR.BIN lists them, the archives beside it have them."""

    def __init__(self, iso):
        self.f = open(iso, "rb")
        for self.base in BASES:
            self.f.seek(self.base + 32 * 2048)
            d = self.f.read(28)
            if d[:20] == b"MICROSOFT*XBOX*MEDIA":
                break
        else:
            raise SystemExit(f"{iso} is not an Xbox 360 ISO")
        nfs = self.folder(*struct.unpack("<II", d[20:28])).get("NFS")
        if not nfs:
            raise SystemExit(f"{iso} has no NFS folder")
        self.archives = self.folder(*nfs)
        z = self.part("ZDIR.BIN")
        self.list = {}
        for i in range(0, len(z) // 24 * 24, 24):
            e = struct.unpack_from("<6I", z, i)
            self.list.setdefault(e[0], e)

    def folder(self, sector, size):
        self.f.seek(self.base + sector * 2048)
        t, todo, seen, out = self.f.read(size), [0], set(), {}
        while todo:
            o = todo.pop()
            if o in seen or o + 14 > len(t):
                continue
            seen.add(o)
            left, right, at, length, _, n = struct.unpack("<HHIIBB", t[o:o + 14])
            if left == 0xFFFF:
                continue
            out[t[o + 14:o + 14 + n].decode("latin1").upper()] = (at, length)
            todo += [x * 4 for x in (left, right) if x]
        return out

    def part(self, archive, at=0, size=None):
        sector, length = self.archives[archive]
        self.f.seek(self.base + sector * 2048 + at)
        return self.f.read(length - at if size is None else size)

    def read(self, name):
        e = self.list.get(name_hash(name.replace("/", "\\")))
        if not e:
            raise SystemExit(f"{name} isn't on the disc")
        archive = next(a for a in self.archives if a.startswith(f"{e[1]:02d}"))
        return self.part(archive, e[2] * 2048, e[4])


# ---- the game's texture packs ----
# (`most`: that many bytes from the start are enough. A 360 texture is only looked at for its name and size.)

def copy_back(out, distance, n):
    s = len(out) - distance
    if distance >= n:
        out += out[s:s + n]
    else:
        out += (bytes(out[s:]) * (n // distance + 1))[:n]


def jdlz(d, most=None):
    size, end = struct.unpack_from("<II", d, 8)
    size = min(size, most or size)
    out, i, f1, f2 = bytearray(), 16, 1, 1
    while i < end and len(out) < size:
        if f1 == 1:
            f1 = d[i] | 0x100
            i += 1
        if f2 == 1:
            f2 = d[i] | 0x100
            i += 1
        if f1 & 1:
            a, b = d[i], d[i + 1]
            i += 2
            if f2 & 1:
                copy_back(out, (a & 0xF) + 1, (b | (a & 0xF0) << 4) + 3)
            else:
                copy_back(out, (b | (a & 0xE0) << 3) + 17, (a & 0x1F) + 3)
            f2 >>= 1
        else:
            out.append(d[i])
            i += 1
        f1 >>= 1
    return bytes(out[:size])


def refpack(d, most=None):
    n = 4 if d[0] & 0x80 else 3
    size, i, out = int.from_bytes(d[2:2 + n], "big"), 2 + n, bytearray()
    while most is None or len(out) < most:
        c = d[i]
        if c < 0x80:
            lit, n, dist = c & 3, (c >> 2 & 7) + 3, ((c & 0x60) << 3) + d[i + 1] + 1
            i += 2
        elif c < 0xC0:
            lit, n, dist = d[i + 1] >> 6, (c & 0x3F) + 4, ((d[i + 1] & 0x3F) << 8) + d[i + 2] + 1
            i += 3
        elif c < 0xE0:
            lit, n, dist = c & 3, ((c & 0x0C) << 6) + d[i + 3] + 5, ((c & 0x10) << 12) + (d[i + 1] << 8) + d[i + 2] + 1
            i += 4
        else:  # (bytes as they are; from 0xFC on the last ones)
            lit, n, dist = ((c & 0x1F) << 2) + 4 if c < 0xFC else c & 3, 0, 0
            i += 1
        out += d[i:i + lit]
        i += lit
        if n:
            copy_back(out, dist, n)
        elif c >= 0xFC:
            break
    if most is None and len(out) != size:
        raise SystemExit("a texture couldn't be unpacked")
    return bytes(out)


def unpack(d, most=None):
    magic = d[:4]
    if magic == b"RFPK":
        return refpack(d[16:], most)
    if magic == b"JDLZ":
        return jdlz(d, most)
    if magic == b"RAWW":
        return d[16:16 + struct.unpack_from("<I", d, 8)[0]]
    if magic == b"\x22\x11\x44\x55":  # parts, each packed
        i, out = 0, bytearray()
        while i + 24 <= len(d) and d[i:i + 4] == magic:
            stored, at = struct.unpack_from("<8xII", d, i)
            if most is None or at < most:
                p = unpack(d[i + 24:i + stored], most)
                if len(out) < at + len(p):
                    out += bytes(at + len(p) - len(out))
                out[at:at + len(p)] = p
            i = (i + stored + 3) & ~3
        return bytes(out)
    raise SystemExit(f"a texture is packed in a way that isn't known ({magic})")


def texture_packs(d):
    """Of each pack in the file: name, textures' records, their formats, data (each (offset, size))."""
    found = []

    def pack(o, e, p):
        while o + 8 <= e:
            i, s = struct.unpack_from("<II", d, o)
            if s > e - o - 8:
                return
            o += 8
            if i & 0x80000000:
                pack(o, o + s, p)
            elif i == 0x33310001:
                p["name"] = d[o + 4:o + 32].split(b"\0")[0].decode("latin1")
            elif i in (0x33310003, 0x33310004, 0x33310005):
                p.setdefault({3: "slots", 4: "records", 5: "formats"}[i & 0xF], (o, s))
            elif i in (0x33320002, 0x33320003):
                p["data"] = (o, s)
            o += s

    def walk(o, e):
        while o + 8 <= e:
            i, s = struct.unpack_from("<II", d, o)
            if s > e - o - 8:
                return
            if i == 0xB3300000:
                found.append({})
                pack(o + 8, o + 8 + s, found[-1])
            elif i & 0x80000000:
                walk(o + 8, o + 8 + s)
            o += 8 + s

    walk(0, len(d))
    return found


def texture(record, fmt, pack, disc):
    return {"key": struct.unpack_from("<I", record, 12)[0], "pack": pack, "mips": record[50],
            "at": struct.unpack_from("<I", record, 20)[0], "size": struct.unpack_from("<I", record, 28)[0],
            "w": struct.unpack_from("<H", record, 40)[0], "h": struct.unpack_from("<H", record, 42)[0],
            "name": record[89:89 + record[88]].rstrip(b"\0").decode("latin1"),
            "format": struct.unpack_from("<I", fmt, 20)[0] & 0x3F if disc else fmt[12:16]}


def textures(d, disc):
    """A file's textures; the mod's with their data."""
    if d[:4] == b"JDLZ":
        d = jdlz(d)
    out, step, page = [], 32 if disc else 24, 4096 if disc else 128
    for p in texture_packs(d):
        if "records" in p and "data" in p:
            (o, s), (f, fs) = p["records"], p["formats"]
            end, base = o + s, (p["data"][0] + page - 1) & -page
            for k in range(fs // step):
                if o + 89 > end:
                    break
                n = 89 + d[o + 88]
                t = texture(d[o:o + n], d[f + step * k:f + step * (k + 1)], p["name"], disc)
                if not disc:
                    t["data"] = d[base + t["at"]:base + t["at"] + t["size"]]
                out.append(t)
                o += n
        elif "slots" in p:  # each packed by itself: record, format, then the data
            o, s = p["slots"]
            for k in range(s // 24):
                at, size = struct.unpack_from("<4xII", d, o + 24 * k)
                b = unpack(d[at:at + size], 0x200 if disc else None)
                for f in range(0x68, 0xE0, 4):  # (the format's word, a little after the name)
                    if f >= 89 + b[88] and (struct.unpack_from("<I", b, f)[0] >> 16 in (0x1A20, 0x1828, 0x2820) if disc
                                            else b[f:f + 3] == b"DXT" or b[f:f + 4] == b"\x15\0\0\0"):
                        break
                else:
                    raise SystemExit(f"a texture of {p['name']} has no format")
                f -= 20 if disc else 12
                t = texture(b[:f], b[f:f + step], p["name"], disc)
                if not disc:
                    t["data"] = b[0x100:]
                out.append(t)
    return out


# ---- the packs ----

def picture(t):
    if t["format"] == b"\x15\0\0\0":  # 32 bits
        return Image.frombytes("RGBA", (t["w"], t["h"]), t["data"][:t["w"] * t["h"] * 4], "raw", "BGRA")
    if t["format"] not in DXT:
        raise SystemExit(f"{t['name']} is in a format that isn't known ({t['format']})")
    size = blocks_size(t["w"], t["h"], DXT[t["format"]])
    head = (b"DDS " + struct.pack("<5I", 124, 0x81007, t["h"], t["w"], size) + bytes(52) +
            struct.pack("<II4s5I", 32, 4, t["format"], 0, 0, 0, 0, 0) + struct.pack("<5I", 0x1000, 0, 0, 0, 0))
    return Image.open(io.BytesIO(head + t["data"][:size])).convert("RGBA")


def blocks_size(w, h, f):
    return (w + 3) // 4 * ((h + 3) // 4) * (8 if f == 18 else 16)


def encode(im, f):
    size = ((im.width + 3) & ~3, (im.height + 3) & ~3)
    if size != im.size:
        im = im.resize(size, Image.NEAREST)
    b = io.BytesIO()
    try:
        im.save(b, "DDS", pixel_format=DXT_NAMES[f])
    except OSError as e:
        raise SystemExit(f"this Pillow can't write DXT textures ({e}): pip install --upgrade pillow")
    return b.getvalue()[128:]


def shrink(im, w, h):  # (a plain average: sharper ways leave halos around letters)
    return im.convert("RGBa").resize((w, h), Image.BOX).convert("RGBA")


def only_white(im):
    """Whether all that can be seen of it is white, or as good as."""
    seen = im.getchannel("A").point(lambda v: 255 if v > 8 else 0)
    if not seen.getbbox():
        return False
    rest = Image.new("RGB", im.size, (255, 255, 255))
    rest.paste(im.convert("RGB"), mask=seen)
    return min(low for low, _ in rest.getextrema()) >= 247


def entry(job):
    game, mod = job
    w, h, im = mod["w"], mod["h"], picture(mod)
    longest = max(game["w"], game["h"])
    most = min(MAX_SIDE, (MAX_TIMES_LOGO if game["pack"] == "LOGOTEXTURES" else MAX_TIMES) * longest)
    while max(w, h) > most:
        w, h = w // 2, h // 2
    raw = DXT.get(mod["format"]) if (w, h) == im.size else None  # (its first level goes in as it is)
    if (w, h) != im.size:
        im = shrink(im, w, h)
    f = raw or 20
    alpha_only = f == 20 and only_white(im)
    levels = max(w, h).bit_length()
    if game["mips"] <= 1:  # (the game shows it at one size: smaller levels only down to the original's)
        levels = min(levels, (max(w, h) // longest).bit_length() + 1)
    data = b""
    for i in range(levels):
        b = mod["data"][:blocks_size(w, h, f)] if raw and i == 0 else encode(im, f)
        data += b"".join(b[k:k + 8] for k in range(0, len(b), 16)) if alpha_only else b
        im = shrink(im, max(im.width // 2, 1), max(im.height // 2, 1))
    return (game["key"], name_hash(game["pack"]), w, h, game["w"], game["h"], ALPHA_ONLY if alpha_only else f, levels,
            zlib.compress(data, 6), len(data))


def write_pack(path, entries):
    entries.sort(key=lambda e: e[:2])
    at = 16 + 40 * len(entries)
    with open(path + ".new", "wb") as o:
        o.write(b"PSTX" + struct.pack("<3I", 1, len(entries), 0))
        for e in entries:
            o.write(struct.pack("<2I6H5I", *e[:8], at, len(e[8]), e[9], 0, 0))
            at += len(e[8])
        for e in entries:
            o.write(e[8])
    os.replace(path + ".new", path)
    print(f"  {os.path.basename(path)}: {len(entries)} textures, {at / 1e6:.1f} MB")


def pairs(job):
    """A file of the game's, and the mod's of the same name: the textures that go in a pack, (the 360's, the mod's)."""
    iso, mod, name, pack = job
    if pack in BUTTONS:
        own = {t["key"]: t for t in textures(Disc(iso).read(name), True)
               if t["pack"] == BUTTON_PACK and t["name"] in BUTTON_NAMES | {"START", "BACK", "DPAD"}}
        return pack, [(own[m["key"]], m) for m in textures(Mod(mod).read(BUTTONS[pack]), False) if m["key"] in own]
    new, out = {t["key"]: t for t in textures(Mod(mod).read(name), False)}, []
    for t in textures(Disc(iso).read(name), True):
        m = new.get(t["key"])
        if not m or m["w"] * m["h"] <= t["w"] * t["h"] or t["format"] == 49 or t["name"] in SKIP:
            continue  # (no larger than the game's own; 49: two channels, not a picture)
        if t["pack"] == BUTTON_PACK and t["name"] in BUTTON_NAMES:
            continue
        out.append((t, m))
    return pack, out


def signature(iso, mod):
    def of(p):
        return [os.path.basename(p), os.path.getsize(p), int(os.path.getmtime(p))]
    files = [mod.path] if mod.zip else [os.path.join(mod.path, n) for n in sorted(mod.names.values())]
    with open(os.path.abspath(__file__), "rb") as f:
        return [zlib.crc32(f.read()), of(iso), *map(of, files)]


def main():
    ap = argparse.ArgumentParser()
    config.add_argument(ap)
    ap.add_argument("--force", action="store_true", help="make them again")
    ap.add_argument("--out", help="another folder for the packs (for a test; always makes them)")
    a = ap.parse_args()
    tc = config.load(a.toolchains)
    iso, mod = tc.path("game.iso"), find_mod(tc.path("mods"))
    out = a.out or os.path.join(ROOT, "out", "mods", "app")
    sig = signature(iso, mod)
    if not a.force and not a.out and all(os.path.exists(os.path.join(out, p)) for p in PACKS) and os.path.exists(STAMP):
        with open(STAMP) as f:
            if json.load(f) == sig:
                print("out/mods/app is up to date")
                return
    start = time.time()
    print(f"HD UI, from {os.path.basename(mod.path)}")
    os.makedirs(out, exist_ok=True)
    jobs = [(iso, mod.path, n, "hdui.pak") for n in FILES] + [(iso, mod.path, BUTTON_FILE, p) for p in BUTTONS]
    todo = []
    with ProcessPoolExecutor(min(os.cpu_count() or 1, 8)) as ex:
        for pack, found in ex.map(pairs, jobs):
            todo += [(pack, p) for p in found]
        made = {p: [] for p in PACKS}
        for (pack, _), e in zip(todo, ex.map(entry, [p for _, p in todo], chunksize=8)):
            made[pack].append(e)
    if not all(made.values()):
        raise SystemExit("HD UI's textures don't match the game's: is it another version?")
    for pack, entries in made.items():
        write_pack(os.path.join(out, pack), entries)
    if not a.out:
        with open(STAMP, "w") as f:
            json.dump(sig, f)
    print(f"  in {time.time() - start:.0f} s")


if __name__ == "__main__":
    main()
