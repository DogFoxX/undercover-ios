#!/usr/bin/env python3
"""Extract the iPhoneOS SDK from an Xcode .xip without a Mac.

xip = XAR archive -> "Content" member (pbzx stream of xz chunks) -> cpio (odc).
Only entries under the selected prefix are written. Symlinks are resolved into
copies after extraction because Windows symlinks need extra privileges.

Usage: python tools/extract_sdk.py <Xcode.xip> <out-dir>
"""
import argparse
import concurrent.futures as cf
import lzma
import os
import shutil
import struct
import sys
import time
import xml.etree.ElementTree as ET
import zlib

SDK_MARKER = "Platforms/iPhoneOS.platform/Developer/SDKs/"


def xar_content_range(f):
    hdr = f.read(28)
    if hdr[:4] != b"xar!":
        raise SystemExit("not a xar/xip archive")
    hsize, _ver, toc_c, _toc_u, _ck = struct.unpack(">HHQQI", hdr[4:])
    f.seek(hsize)
    toc = ET.fromstring(zlib.decompress(f.read(toc_c)))
    heap = hsize + toc_c
    for fe in toc.iter("file"):
        if fe.findtext("name") == "Content":
            d = fe.find("data")
            return heap + int(d.findtext("offset")), int(d.findtext("length"))
    raise SystemExit("xip has no Content member")


def pbzx_chunks(f, start, length):
    f.seek(start)
    if f.read(4) != b"pbzx":
        raise SystemExit("Content is not pbzx")
    f.read(8)
    end = start + length
    while f.tell() < end:
        flags, size = struct.unpack(">QQ", f.read(16))
        data = f.read(size)
        yield data, (data[:6] == b"\xfd7zXZ\x00")


def decode(chunk):
    data, compressed = chunk
    return lzma.decompress(data) if compressed else data


def decompressed_stream(f, start, length, workers):
    with cf.ThreadPoolExecutor(workers) as ex:
        pending = []
        for ch in pbzx_chunks(f, start, length):
            pending.append(ex.submit(decode, ch))
            if len(pending) >= workers * 3:
                yield pending.pop(0).result()
        for p in pending:
            yield p.result()


class Reader:
    def __init__(self, it):
        self.it = it
        self.buf = bytearray()
        self.pos = 0
        self.total = 0

    def read(self, n):
        while len(self.buf) - self.pos < n:
            nxt = next(self.it, None)
            if nxt is None:
                break
            del self.buf[: self.pos]
            self.pos = 0
            self.buf += nxt
        out = bytes(self.buf[self.pos : self.pos + n])
        self.pos += len(out)
        self.total += len(out)
        return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("xip")
    ap.add_argument("out")
    ap.add_argument("--workers", type=int, default=os.cpu_count() or 4)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    links = []
    prefixes = set()
    t0 = time.time()
    written = 0
    with open(a.xip, "rb") as f:
        start, length = xar_content_range(f)
        r = Reader(decompressed_stream(f, start, length, a.workers))
        last = 0
        while True:
            h = r.read(76)
            if len(h) < 76:
                break
            if h[:6] != b"070707":
                raise SystemExit(f"bad cpio header at {r.total}")
            mode = int(h[18:24], 8)
            namesize = int(h[59:65], 8)
            filesize = int(h[65:76], 8)
            name = r.read(namesize)[:-1].decode("utf-8", "replace")
            if name == "TRAILER!!!":
                break
            i = name.find(SDK_MARKER)
            # Only the real platform tree; Xcode also ships placeholder copies
            # (files filled with "NULLcanary") under other prefixes.
            want = i >= 0 and name[:i].endswith("Xcode.app/Contents/Developer/")
            if i >= 0:
                prefixes.add(name[:i])
            if want:
                rel = name[i + len(SDK_MARKER) :]
                want = rel.startswith("iPhoneOS") and rel != ""
            body = r.read(filesize) if (want or filesize < (64 << 20)) else None
            if body is None:
                # skip large unwanted members without holding them
                left = filesize
                while left:
                    left -= len(r.read(min(left, 16 << 20)))
            if not want:
                if r.total - last > (1 << 30):
                    last = r.total
                    print(f"  scanned {r.total >> 30} GiB, wrote {written} files, {time.time()-t0:.0f}s", flush=True)
                continue
            dst = os.path.join(a.out, *rel.split("/"))
            kind = mode & 0o170000
            if kind == 0o040000:
                os.makedirs(dst, exist_ok=True)
            elif kind == 0o120000:
                links.append((dst, body.decode()))
            elif kind == 0o100000:
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                with open(dst, "wb") as o:
                    o.write(body)
                written += 1
    # Resolve symlinks into copies (repeat until stable for chained links).
    for _ in range(8):
        remaining = []
        for dst, target in links:
            src = os.path.normpath(os.path.join(os.path.dirname(dst), target))
            if not os.path.exists(src):
                remaining.append((dst, target))
                continue
            if os.path.exists(dst):
                continue
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            if os.path.isdir(src):
                shutil.copytree(src, dst)
            else:
                shutil.copy2(src, dst)
        if len(remaining) == len(links):
            break
        links = remaining
    for dst, target in links:
        print(f"  unresolved link {dst} -> {target}")
    for p in sorted(prefixes):
        print(f"  platform prefix seen: {p}")
    print(f"done: {written} files in {time.time()-t0:.0f}s")


if __name__ == "__main__":
    sys.exit(main())
