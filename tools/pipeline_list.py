"""The list of shaders and pipelines the game uses, which the app builds at its first start instead of
in the middle of the game (a new one stops it for 50 to 300 ms).

  python tools/pipeline_list.py add <record> [...]     # puts records into assets/pipelines.txt
  python tools/pipeline_list.py log <log.txt>          # how much of what a phone made is in the list
  python tools/pipeline_list.py build                  # out/pipelines.bin, for the IPA (build_ipa.py runs it)

A record is a desktop run's (PS_PIPELINE_RECORD=<file>, tests/desktop/pipeline_recorder.cpp) or a
phone's own: cache/pipelines.bin in the app's folder in Files. Format: src/gpu/pipeline_record.h.
A phone's record put at the project root (pipelines.bin) is added by `build`, so by each IPA build. It
has the game's shaders, so it isn't committed; the list is.

assets/pipelines.txt has none of the game's code: a shader is its hash, its place in the game's program
(out/private/tu3/image.bin) and the words that Direct3D fills in as the game runs (the layout of its
vertices). `build` reads the rest from your copy of the game.
"""
import os
import re
import struct
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
LIST = os.path.join(ROOT, "assets", "pipelines.txt")
IMAGE = os.path.join(ROOT, "out", "private", "tu3", "image.bin")
OUT = os.path.join(ROOT, "out", "pipelines.bin")
PHONE = os.path.join(ROOT, "pipelines.bin")
HEAD = b"PSPL" + struct.pack("<I", 3)


def read(path):
    """Shaders by hash (the whole record) and pipelines, in order. A record cut short at its end is left out."""
    d = open(path, "rb").read()
    if d[:8] != HEAD:
        raise SystemExit(f"{path}: not a version 3 pipeline record")
    shaders, pipes, i = {}, {}, 8
    while i < len(d):
        if d[i] == ord("S") and i + 17 <= len(d):
            h, _, n = struct.unpack_from("<QII", d, i + 1)
            end = i + 17 + 4 * n
            if end > len(d):
                break
            shaders[h] = d[i:end]
        elif d[i] == ord("P"):
            end = i + 97
            if end > len(d):
                break
            pipes[d[i + 1:end]] = True
        else:
            break
        i = end
    return shaders, pipes


def outdated(pipes, listed):
    """Those of a record's pipelines that only an older app made (a phone's record keeps them all)."""
    out, dated = set(), False
    for p in pipes:
        _, ps, inputs, color, bits = struct.unpack_from("<QQ3I", p)
        dated = dated or bool(bits & 2)  # the alpha test's bit: from here on it is 0.1.0-6 or newer
        if ps and not inputs and not color:  # depth only: has no pixel shader since 0.1.0-4 (SetDepthOnly)
            out.add(p)
        elif not dated and p not in listed and p[:24] + struct.pack("<I", bits | 2) + p[28:] in listed:
            out.add(p)  # tests alpha, from before the bit was there
    return out


def fnv(b, h=1469598103934665603):  # metal_renderer.mm's Fnv
    for c in b:
        h = ((h ^ c) * 1099511628211) & (2 ** 64 - 1)
    return h


def pixel_key(p):  # its PixelKey: what the log names a pixel shader by
    h = struct.unpack_from("<Q", p, 8)[0]
    for v in struct.unpack_from("<4I", p, 16):
        h = fnv(struct.pack("<Q", v), h)
    return h


def place(im, words):
    """Where a shader is in the program, and {word: value} where it differs there. None: not in it."""
    n = len(words)
    b = struct.pack(f">{n}I", *words)
    at = im.find(b)
    if at >= 0:
        return at, {}
    starts = set()
    for run in (6, 4, 3, 2, 1):  # runs of its instructions (12 bytes) that are in the program place the rest
        for k in range(0, len(b) - 12 * run + 1, 12):
            part = b[k:k + 12 * run]
            if part.count(0) > len(part) * 3 // 4:
                continue
            i, tries = im.find(part), 0
            while i >= 0 and tries < 400:
                if 0 <= i - k <= len(im) - len(b):
                    starts.add(i - k)
                i, tries = im.find(part, i + 1), tries + 1
        if starts and run <= 2:
            break
    best = None
    for o in starts:
        there = struct.unpack_from(f">{n}I", im, o)
        diff = {i: words[i] for i in range(n) if there[i] != words[i]}
        if best is None or len(diff) < len(best[1]):
            best = o, diff
    return best if best and len(best[1]) <= n // 3 else None


def load():
    """assets/pipelines.txt: {hash: (stage, words, offset, {word: value})}, {pipeline: True}."""
    shaders, pipes = {}, {}
    if os.path.exists(LIST):
        for line in open(LIST, encoding="ascii"):
            f = line.split()
            if f and f[0] == "S":
                diff = dict((int(i), int(v, 16)) for i, v in (x.split(":") for x in f[5:]))
                shaders[int(f[1], 16)] = int(f[2]), int(f[3]), int(f[4], 16), diff
            elif f and f[0] == "P":
                pipes[bytes.fromhex(f[1])] = True
    return shaders, pipes


def add(paths):
    im = open(IMAGE, "rb").read()
    shaders, pipes = load()
    for path in paths:
        s, p = read(path)
        before, left, old = len(pipes), set(), outdated(p, pipes)
        for h, r in s.items():
            if h in shaders:
                continue
            _, stage, n = struct.unpack_from("<QII", r, 1)
            at = place(im, struct.unpack(f"<{n}I", r[17:]))
            if at:
                shaders[h] = stage, n, *at
            else:
                left.add(h)
        for k in p:
            if k not in old and not left & set(struct.unpack_from("<QQ", k)):
                pipes[k] = True
        print(f"{path}: {len(p)} pipelines, {len(pipes) - before} new"
              + (f"; {len(old)} from an older app, left out" if old else "")
              + (f"; {len(left)} shaders aren't in the program, left out" if left else ""))
    used = {h for p in pipes for h in struct.unpack_from("<QQ", p)} - {0}  # (0: no pixel shader)
    with open(LIST, "w", encoding="ascii", newline="\n") as f:
        f.write("# Made by tools/pipeline_list.py, which says what this is.\n")
        for h, (stage, n, at, diff) in shaders.items():
            if h in used:
                f.write(" ".join([f"S {h:016X} {stage} {n} {at:X}"] + [f"{i}:{v:X}" for i, v in diff.items()]) + "\n")
        for p in pipes:
            f.write(f"P {p.hex().upper()}\n")
    print(f"assets/pipelines.txt: {len(pipes)} pipelines, {len(used)} shaders")


def build():
    if os.path.exists(PHONE):
        add([PHONE])
    im = open(IMAGE, "rb").read()
    shaders, pipes = load()
    out = [HEAD]
    for h, (stage, n, at, diff) in shaders.items():
        words = list(struct.unpack_from(f">{n}I", im, at))
        for i, v in diff.items():
            words[i] = v
        got = 1469598103934665603 ^ stage  # DecodeShader's hash
        for w in words:
            got = ((got ^ w) * 1099511628211) & (2 ** 64 - 1)
        if got != h:
            raise SystemExit(f"shader {h:016X} isn't at {at:X} in {IMAGE}: another version of the game?")
        out.append(b"S" + struct.pack("<QII", h, stage, n) + struct.pack(f"<{n}I", *words))
    out += [b"P" + p for p in pipes]
    with open(OUT, "wb") as f:
        f.write(b"".join(out))
    print(f"out/pipelines.bin: {len(pipes)} pipelines, {len(shaders)} shaders, {os.path.getsize(OUT) >> 10} KiB")


def compare(log):
    shaders, pipes = load()
    text = open(log, encoding="utf-8", errors="replace").read()
    keys, pixel = {fnv(p) for p in pipes}, {pixel_key(p) for p in pipes}
    made = {int(k, 16) for k in re.findall(r"new pipeline (\w{16})", text)}
    built = {(k, int(h, 16)) for k, h in re.findall(r"compiled (vertex|pixel) shader (\w{16})", text)}
    print(f"pipelines named in the log: {len(made)}, in the list: {len(made & keys)}")
    print(f"shaders named in the log: {len(built)}, in the list: "
          f"{sum(h in (shaders if k == 'vertex' else pixel) for k, h in built)}")


def main():
    a = sys.argv[1:]
    if a[:1] == ["add"] and a[1:]:
        add(a[1:])
    elif a[:1] == ["log"] and len(a) == 2:
        compare(a[1])
    elif a == ["build"]:
        build()
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
