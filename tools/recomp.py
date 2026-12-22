#!/usr/bin/env python3
"""Full recompilation pipeline for the game with Title Update 3 applied (the
only build the app runs).

  python tools/tu3.py        # first: the disc's default.xex with TU3 applied
  python tools/recomp.py     # (both take --toolchains <toolchain.yml>)

1. XenonAnalyse out/private/tu3/default.xex -> out/recomp/switch_tables.toml,
   plus recomp/manual_switch_tables.toml
2. XenonRecomp recomp/undercover.toml -> out/recomp/ppc
3. summarises warnings/errors from out/recomp/recomp.log (exit 1 on errors)

extract_xex (reading default.xex out of the ISO) is used by tools/tu3.py.
"""
import argparse
import bisect
import os
import re
import shutil
import struct
import subprocess
import sys
from collections import Counter

import config

ROOT = config.ROOT
BASES = (0xFD90000, 0x2080000, 0x18300000, 0)


def extract_xex(iso, dst):
    with open(iso, "rb") as f:
        for base in BASES:
            f.seek(base + 32 * 2048)
            vd = f.read(28)
            if vd[:20] == b"MICROSOFT*XBOX*MEDIA":
                break
        else:
            raise SystemExit("not an Xbox 360 ISO")
        root, size = struct.unpack("<II", vd[20:28])
        f.seek(base + root * 2048)
        table = f.read(size)

        def walk(off):
            if off + 14 > len(table):
                return
            l, r, sec, sz, _attr, nl = struct.unpack("<HHIIBB", table[off:off + 14])
            if l == 0xFFFF:
                return
            if l:
                yield from walk(l * 4)
            yield table[off + 14:off + 14 + nl].decode(), sec, sz
            if r:
                yield from walk(r * 4)

        for name, sec, sz in walk(0):
            if name.lower() == "default.xex":
                f.seek(base + sec * 2048)
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                with open(dst, "wb") as o:
                    o.write(f.read(sz))
                return
    raise SystemExit("default.xex not found on the disc")


# The recompiler emits the PowerPC memory barriers as comments only. The
# console orders memory weakly, as ARM does, and the game relies on these to
# publish data between threads (job threads, producer/consumer queues). x86
# hides the omission (stores are not reordered there); on the iPhone it does
# not. Each becomes a fence: sync a full one, lwsync and eieio acquire/release
# (they do not order a store before a later load).
FENCES = {"sync": "__ATOMIC_SEQ_CST", "lwsync": "__ATOMIC_ACQ_REL", "eieio": "__ATOMIC_ACQ_REL"}
FENCE_RE = re.compile(r"(\t// (sync|lwsync|eieio) )(\r?\n)(?!\t__atomic_thread_fence)")


def add_fences(ppc):
    total = 0
    for f in sorted(os.listdir(ppc)):
        if not f.endswith(".cpp"):
            continue
        path = os.path.join(ppc, f)
        with open(path, newline="") as h:
            src = h.read()
        out, n = FENCE_RE.subn(lambda m: f"{m.group(1)}{m.group(3)}\t__atomic_thread_fence({FENCES[m.group(2)]});{m.group(3)}",
                               src)
        if n:
            total += n
            with open(path, "w", newline="") as h:
                h.write(out)
    return total


# The main thread hands frames to RenderThread through a command queue, with plain stores and loads in
# many inlined places: an entry, then the queue's write pointer, then its count; and a flag for the whole
# frame. The Xbox CPU shows one core's stores to another in the order they were made; ARM need not, and
# RenderThread then runs an entry that isn't there yet (ProStreet's port crashed so on the iPhone, with the
# same code). Every routine that uses one of these addresses gets that order: a release before each store, an
# acquire after each load (but the stack's and the thread's own).
ORDERED = (0x836D4150, 0x832AAD00)  # the queue, the frame flag
ORDER_ST = re.compile(r"\t// (?:stw|stb|stwx|stbx) r\d+,(?!-?\d+\(r1\))(?!r1,)")
ORDER_LD = re.compile(r"\t// (?:lwz|lbz|lwzx|lbzx) r\d+,(?!-?\d+\(r(?:1|13)\))")


def order_queue(ppc):
    """Adds those fences to the generated code; returns (routines, fences)."""
    forms = [(((a + 0x8000) >> 16) & 0xFFFF, ((a & 0xFFFF) ^ 0x8000) - 0x8000) for a in ORDERED]
    lis = {hi - 0x10000 if hi & 0x8000 else hi: lo for hi, lo in forms}
    lis_re = re.compile(r"\t// lis (r\d+),(-?\d+)\r?$")
    use_re = re.compile(r"\t// (?:addi r\d+,(r\d+),(-?\d+)|\w+ r\d+,(-?\d+)\((r\d+)\))\r?$")
    routines = fences = 0
    for f in sorted(os.listdir(ppc)):
        if not f.startswith("ppc_recomp.") or not f.endswith(".cpp"):
            continue
        path = os.path.join(ppc, f)
        with open(path, newline="") as h:
            parts = re.split(r"(?m)^(?=PPC_FUNC_IMPL\()", h.read())
        changed = False
        for k, body in enumerate(parts):
            if not any(f",{hi}" in body for hi in lis):
                continue
            regs, uses = {}, False
            lines = body.split("\n")
            for line in lines:
                if m := lis_re.match(line):
                    regs[m[1]] = int(m[2])
                elif m := use_re.match(line):
                    reg, low = (m[1], m[2]) if m[1] else (m[4], m[3])
                    if reg in regs and lis.get(regs[reg]) == int(low):
                        uses = True
                        break
            if not uses:
                continue
            out, acquire = [], False
            for line in lines:
                if acquire and line.startswith(("\t//", "loc_", "}")):  # (the load is over)
                    out.append("\t__atomic_thread_fence(__ATOMIC_ACQUIRE);")
                    fences, acquire = fences + 1, False
                out.append(line)
                if ORDER_ST.match(line):
                    out.append("\t__atomic_thread_fence(__ATOMIC_RELEASE);")
                    fences += 1
                elif ORDER_LD.match(line):
                    acquire = True
            parts[k] = "\n".join(out)
            routines += 1
            changed = True
        if changed:
            with open(path, "w", newline="") as h:
                h.write("".join(parts))
    return routines, fences


def lost_branches(ppc, image):
    """Branches the recompiler could not place: it leaves "// ERROR <target>" and
    a bare return, with no warning. Returns those in routines without .pdata,
    whose end is guessed: give such a routine its size in recomp/undercover.toml.
    (A target inside a .pdata function comes from exception-table words or
    handlers taken for code; the function itself is whole.)"""
    with open(image, "rb") as f:
        img = f.read()
    pe = struct.unpack_from("<I", img, 0x3C)[0]
    sections = pe + 24 + struct.unpack_from("<H", img, pe + 20)[0]
    known = []
    for i in range(struct.unpack_from("<H", img, pe + 6)[0]):
        s = img[sections + i * 40:sections + i * 40 + 40]
        if s[:8].rstrip(b"\0") == b".pdata":
            size, va = struct.unpack_from("<II", s, 8)
            for k in range(va, va + size, 8):
                start, info = struct.unpack_from(">II", img, k)
                if start:
                    known.append((start, start + ((info >> 8) & 0x3FFFFF) * 4))
    if not known:
        raise SystemExit("no .pdata in the image: lost branches cannot be checked")
    known.sort()
    starts = [a for a, _ in known]
    lost = []
    for f in sorted(os.listdir(ppc)):
        if not f.endswith(".cpp"):
            continue
        fn = "?"
        with open(os.path.join(ppc, f)) as h:
            for line in h:
                if line.startswith("PPC_FUNC_IMPL("):
                    fn = line[len("PPC_FUNC_IMPL("):].split(")")[0]
                elif "// ERROR " in line:
                    target = int(line.split("// ERROR ")[1].split()[0].rstrip(":"), 16)
                    i = bisect.bisect_right(starts, target) - 1
                    if i < 0 or target >= known[i][1]:
                        lost.append(f"{fn}: branch to {target:08X} became a return")
    return lost


def cut_short(ppc):
    """Routines whose last instruction can fall through: a conditional return or
    branch. The recompiler took that for their end, with no warning, so the code
    after it never runs (memset lost its last two stores this way). Give such a
    routine its size in recomp/undercover.toml. (Ending on a call is fine: those
    calls, throw and exit, never return.)"""
    cut = []
    for f in sorted(os.listdir(ppc)):
        if not f.endswith(".cpp"):
            continue
        fn, last = None, ""
        with open(os.path.join(ppc, f)) as h:
            for line in h:
                if line.startswith("PPC_FUNC_IMPL("):
                    fn, last = line[len("PPC_FUNC_IMPL("):].split(")")[0], ""
                elif line.startswith("\t// ") and not line.startswith("\t// ERROR"):
                    last = line[4:].strip()
                elif line.startswith("}") and fn:
                    op = last.split()[0] if last else ""
                    if op.startswith("b") and op not in ("b", "bl", "blr", "bctr", "bctrl"):
                        cut.append(f"{fn}: ends on \"{last}\", the code after it is lost")
                    fn = None
    return cut


def update(new, old):
    """Makes `old` the same as `new`, touching only the files that differ; removes `new`."""
    os.makedirs(old, exist_ok=True)
    changed = 0
    names = set(os.listdir(new))
    for f in names:
        a, b = os.path.join(new, f), os.path.join(old, f)
        if not os.path.exists(b) or open(a, "rb").read() != open(b, "rb").read():
            os.replace(a, b)
            changed += 1
    for f in set(os.listdir(old)) - names:
        os.remove(os.path.join(old, f))
    shutil.rmtree(new)
    return changed


def main():
    ap = argparse.ArgumentParser()
    config.add_argument(ap)
    a = ap.parse_args()
    XR = config.load(a.toolchains).xenonrecomp
    exe = ".exe" if os.name == "nt" else ""
    analyse = os.path.join(XR, "build", "XenonAnalyse", "XenonAnalyse" + exe)
    recomp = os.path.join(XR, "build", "XenonRecomp", "XenonRecomp" + exe)
    out = os.path.join(ROOT, "out", "recomp")
    private = os.path.join(ROOT, "out", "private", "tu3")
    xex = os.path.join(private, "default.xex")
    if not os.path.exists(xex):
        raise SystemExit("out/private/tu3/default.xex is missing; run tools/tu3.py first")
    tables = os.path.join(out, "switch_tables.toml")
    os.makedirs(out, exist_ok=True)
    subprocess.run([analyse, xex, tables], check=True, capture_output=True)
    with open(tables, "a") as t, open(os.path.join(ROOT, "recomp", "manual_switch_tables.toml")) as m:
        t.write("\n# ---- MANUAL (recomp/manual_switch_tables.toml) ----\n" + m.read())

    final = os.path.join(out, "ppc")
    ppc = os.path.join(out, "ppc.new")  # (made aside: files that come out the same keep their time, so
    #                                       only what changed is compiled again)
    log = os.path.join(out, "recomp.log")
    image = os.path.join(private, "image.bin")
    if not os.path.exists(image):
        subprocess.run([os.path.join(ROOT, "out", "xexdump" + exe), xex, image], check=True)
    # Word-table switches XenonAnalyse misses (their labels must not become functions).
    inline = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "find_inline_switches.py"), image, tables],
                            check=True, capture_output=True, text=True)
    with open(tables, "a") as t:
        t.write("\n# ---- GENERATED (tools/find_inline_switches.py) ----\n" + inline.stdout)
    print(inline.stdout.splitlines()[0].lstrip("# "))
    # Code pointers are recomputed from scratch every run, so stale entries drop out.
    pointers_file = os.path.join(ROOT, "recomp", "code_pointers.txt")
    pointers = set()
    base_toml = open(os.path.join(ROOT, "recomp", "undercover.toml")).read()
    gen_toml = os.path.join(ROOT, "recomp", ".undercover.gen.toml")

    # Recompile, then look for code pointers that are not function starts yet;
    # add them as analysed functions (size 0) and repeat until none are new.
    for rnd in range(4):
        extra = "".join(f"    {{ address = {p}, size = 0 }},\n" for p in sorted(pointers))
        with open(gen_toml, "w") as g:
            g.write(base_toml.replace("functions = [\n", "functions = [\n" + extra, 1)
                    .replace('"../out/recomp/ppc"', '"../out/recomp/ppc.new"', 1))
        shutil.rmtree(ppc, ignore_errors=True)
        os.makedirs(ppc)
        with open(log, "w") as lf:
            try:  # (well under a minute; analysis that runs away takes all the memory there is)
                subprocess.run([recomp, gen_toml, os.path.join(XR, "XenonUtils", "ppc_context.h")], check=True,
                               stdout=lf, stderr=subprocess.STDOUT, timeout=300)
            except subprocess.TimeoutExpired:
                raise SystemExit("XenonRecomp ran away: an entry in the functions list is probably mid-function "
                                 f"(see {os.path.relpath(gen_toml, ROOT)})")
        found = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "find_code_pointers.py"),
                                "--skip-reloc", image,
                                os.path.join(ppc, "ppc_func_mapping.cpp"), tables], check=True,
                               capture_output=True, text=True).stdout.split()
        new = set(found) - pointers
        print(f"round {rnd + 1}: {len(pointers)} code-pointer functions, {len(new)} new", flush=True)
        if not new:
            break
        pointers |= new
    with open(pointers_file, "w") as f:
        f.write("# Function entry points known only from code pointers (tools/find_code_pointers.py).\n")
        f.write("# Generated by tools/recomp.py; recompiled as analysed functions.\n")
        f.write("".join(p + "\n" for p in sorted(pointers)))

    print(f"memory barriers made fences: {add_fences(ppc)}")
    routines, fences = order_queue(ppc)
    print(f"render queue: {fences} fences in {routines} routines")
    if routines < 90:  # (as found by hand in the disassembly: 91 use the queue, 3 the flag, 2 of them both)
        raise SystemExit("the render queue's routines weren't found: its order isn't kept")

    lines = [l.strip() for l in open(log) if l.strip() and not l.startswith("Recompiling functions")]
    kinds = Counter(re.sub(r"[0-9A-F]{8}", "X", l) for l in lines)
    files = len(os.listdir(ppc))
    print(f"generated {files} files in {os.path.relpath(ppc, ROOT)}")
    for k, n in kinds.most_common():
        print(f"  {n:6d}  {k}")
    lost = lost_branches(ppc, image) + cut_short(ppc)
    for l in lost:
        print(f"  ERROR {l}")
    if not kinds and not lost:
        print("  no warnings or errors")
    print(f"changed: {update(ppc, final)} files")
    return 1 if kinds or lost else 0


if __name__ == "__main__":
    sys.exit(main())
