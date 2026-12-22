#!/usr/bin/env python3
"""Unpack Title Update 3 for the recompilation (tools/recomp.py), which is of the
game with TU3 applied.

  python tools/tu3.py [--toolchains <toolchain.yml>]

The ISO and TU3 come from toolchain.yml (game.iso, game.tu3). TU3.zip holds one
title-update package (STFS, "LIVE") per disc version; a bare package works too. The
package used is the one whose header carries the disc executable's media ID
(not the folder name it sits in). Its files go to out/private/tu3/, then
default.xexp is applied to out/private/default.xex (out/xexpatch.exe) and the
patched image is dumped (out/xexdump.exe):

  out/private/tu3/default.xex   patched executable
  out/private/tu3/image.bin     its decrypted image
  out/private/tu3/<files>       the update's data files (update:\\)
"""
import argparse
import os
import struct
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import config  # noqa: E402
import recomp  # noqa: E402  (extract_xex)


def xex_media_id(xex):
    """Media ID from the XEX2 execution-info optional header (0x00040006)."""
    if xex[:4] != b"XEX2":
        raise SystemExit("default.xex is not XEX2")
    count = struct.unpack(">I", xex[0x14:0x18])[0]
    for i in range(count):
        key, val = struct.unpack(">II", xex[0x18 + i * 8:0x20 + i * 8])
        if key == 0x00040006:
            return struct.unpack(">I", xex[val:val + 4])[0]
    raise SystemExit("default.xex has no execution info")


def stfs_header(pkg):
    """(media ID, title ID, display name) of an STFS package."""
    if pkg[:4] not in (b"LIVE", b"PIRS", b"CON "):
        return None
    media = struct.unpack(">I", pkg[0x354:0x358])[0]
    title = struct.unpack(">I", pkg[0x360:0x364])[0]
    name = pkg[0x411:0x491].decode("utf-16-be", "replace").split("\0")[0]
    return media, title, name


def stfs_files(pkg):
    """{path: bytes} of an STFS package (read-only layout; files stored in consecutive blocks)."""
    hdr = struct.unpack(">I", pkg[0x340:0x344])[0]
    per = 1 if pkg[0x37B] & 1 else 2  # hash tables per level: 1 for read-only (LIVE/PIRS) packages
    ft_count = struct.unpack("<H", pkg[0x37C:0x37E])[0]
    ft_block = pkg[0x37E] | pkg[0x37F] << 8 | pkg[0x380] << 16
    base0 = (hdr + 0xFFF) & ~0xFFF

    def offset(block):
        idx, step = block, 170
        for _ in range(3):
            idx += ((block + step) // step) * per
            if block < step:
                break
            step *= 170
        return base0 + (idx << 12)

    entries = []
    for i in range(ft_count):
        o = offset(ft_block + i)
        for j in range(64):
            e = pkg[o + j * 64:o + j * 64 + 64]
            nl = e[0x28] & 0x3F
            if not nl:
                continue
            entries.append(dict(name=e[:nl].decode("latin1"), dir=bool(e[0x28] & 0x80), consec=bool(e[0x28] & 0x40),
                                blocks=e[0x29] | e[0x2A] << 8 | e[0x2B] << 16,
                                start=e[0x2F] | e[0x30] << 8 | e[0x31] << 16,
                                parent=struct.unpack(">h", e[0x32:0x34])[0], size=struct.unpack(">I", e[0x34:0x38])[0]))

    def path(e):
        p = [e["name"]]
        while 0 <= e["parent"] < len(entries):
            e = entries[e["parent"]]
            p.append(e["name"])
        return "/".join(reversed(p))

    out = {}
    for e in entries:
        if e["dir"]:
            continue
        if not e["consec"]:
            raise SystemExit(f"{e['name']}: fragmented STFS file (not supported)")
        data = bytearray()
        for k in range(e["blocks"]):
            o = offset(e["start"] + k)
            data += pkg[o:o + 0x1000]
        out[path(e)] = bytes(data[:e["size"]])
    return out


def main():
    ap = argparse.ArgumentParser()
    config.add_argument(ap)
    a = ap.parse_args()
    tc = config.load(a.toolchains)
    a.iso, a.zip = tc.path("game.iso"), tc.path("game.tu3")
    exe = ".exe" if os.name == "nt" else ""
    private = os.path.join(ROOT, "out", "private")
    xex_path = os.path.join(private, "default.xex")
    recomp.extract_xex(a.iso, xex_path)
    media = xex_media_id(open(xex_path, "rb").read())
    print(f"disc executable: media ID {media:08X}")

    chosen = None
    if zipfile.is_zipfile(a.zip):
        with zipfile.ZipFile(a.zip) as z:
            pkgs = [(info.filename, z.read(info)) for info in z.infolist() if not info.is_dir()]
    else:
        pkgs = [(os.path.basename(a.zip), open(a.zip, "rb").read())]
    for name, pkg in pkgs:
        h = stfs_header(pkg)
        if not h:
            continue
        print(f"  {name}: media {h[0]:08X}, title {h[1]:08X}, {h[2]!r}")
        if h[0] == media:
            chosen = pkg
    if not chosen:
        raise SystemExit(f"no package in {a.zip} has media ID {media:08X}")

    tu = os.path.join(private, "tu3")
    os.makedirs(tu, exist_ok=True)
    for name, data in stfs_files(chosen).items():
        with open(os.path.join(tu, name), "wb") as f:
            f.write(data)
        print(f"  {name} ({len(data)} bytes)")
    patched = os.path.join(tu, "default.xex")
    subprocess.run([os.path.join(ROOT, "out", "xexpatch" + exe), xex_path, os.path.join(tu, "default.xexp"), patched],
                   check=True)
    subprocess.run([os.path.join(ROOT, "out", "xexdump" + exe), patched, os.path.join(tu, "image.bin")], check=True)


if __name__ == "__main__":
    main()
