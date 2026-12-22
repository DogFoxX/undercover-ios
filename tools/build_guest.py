#!/usr/bin/env python3
"""Compile the recompiled game code (out/recomp/ppc) into a static library.

  python tools/build_guest.py --target win   # x64 Windows (desktop host), clang-cl
  python tools/build_guest.py --target ios   # arm64 iOS device

The code is the game with Title Update 3 applied (tools/recomp.py). Objects are
cached under out/guest/<target>/ and only rebuilt when their source is newer.
The library is guest.lib (win) or libguest.a (ios) there. It also holds
src/guest/build_info.cpp, which describes the build to the runtime
(src/runtime/guest_build.h).
"""
import argparse
import concurrent.futures as cf
import os
import subprocess
import sys
import time

import config

ROOT = config.ROOT
# The oldest CPU iOS 18 (the app's minimum) runs on. Without it clang targets
# apple-a7 (ARMv8.0): atomics as ldaxr/stxr loops, the A7's scheduling model.
IOS_CPU = "apple-a12"


BUILD_INFO = os.path.join(ROOT, "src", "guest", "build_info.cpp")


def compile_cmd(tc, target, src, obj, opt, ppc):
    LLVM = tc.llvm
    SIMDE = os.path.join(tc.xenonrecomp, "thirdparty", "simde")
    if target == "win":
        return [os.path.join(LLVM, "clang-cl.exe"), "/nologo", "/c", "/std:c++20", f"/{opt}", "/MT", "/EHs-c-",
                "-msse4.1", "-Wno-everything", f"/I{ppc}", f"/I{SIMDE}", src, f"/Fo{obj}"]
    return [os.path.join(LLVM, "clang++.exe"), "--target=arm64-apple-ios17.0", f"-mcpu={IOS_CPU}", "-isysroot", tc.sdk,
            "-std=c++20",
            f"-{opt}", "-g0", "-fno-exceptions", "-fno-rtti", "-Wno-everything", f"-I{ppc}", f"-I{SIMDE}",
            "-c", src, "-o", obj]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", choices=["win", "ios"], required=True)
    ap.add_argument("--opt", default="O2")
    ap.add_argument("--jobs", type=int, default=os.cpu_count())
    config.add_argument(ap)
    a = ap.parse_args()
    tc = config.load(a.toolchains)
    LLVM = tc.llvm

    ppc = os.path.join(ROOT, "out", "recomp", "ppc")
    out = os.path.join(ROOT, "out", "guest", a.target)
    os.makedirs(out, exist_ok=True)
    srcs = [os.path.join(ppc, f) for f in sorted(os.listdir(ppc)) if f.endswith(".cpp")] + [BUILD_INFO]
    # Flags changed since the cached objects were built: rebuild them all.
    stamp = os.path.join(out, "flags.txt")
    flags = " ".join(compile_cmd(tc, a.target, "SRC", "OBJ", a.opt, ppc))
    # (no stamp yet: the iOS objects predate -mcpu; the desktop ones are current)
    stale = open(stamp).read() != flags if os.path.exists(stamp) else a.target == "ios"
    objs, todo = [], []
    for src in srcs:
        obj = os.path.join(out, os.path.basename(src)[:-4] + ".o")
        objs.append(obj)
        # (build_info.cpp is tiny and depends on runtime headers: always rebuilt)
        if stale or src == BUILD_INFO or not os.path.exists(obj) or os.path.getmtime(obj) < os.path.getmtime(src):
            todo.append((src, obj))

    t0 = time.time()
    print(f"{a.target}: compiling {len(todo)}/{len(srcs)} files with {a.jobs} jobs", flush=True)
    failed = []
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        futs = {ex.submit(subprocess.run, compile_cmd(tc, a.target, s, o, a.opt, ppc), capture_output=True,
                          text=True): s for s, o in todo}
        for i, fu in enumerate(cf.as_completed(futs), 1):
            r = fu.result()
            if r.returncode:
                failed.append(futs[fu])
                sys.stderr.write(r.stdout + r.stderr)
            if i % 50 == 0:
                print(f"  {i}/{len(todo)} ({time.time() - t0:.0f}s)", flush=True)
    if failed:
        raise SystemExit(f"{len(failed)} files failed")

    if a.target == "win":
        lib = os.path.join(out, "guest.lib")
        cmd = [os.path.join(LLVM, "llvm-lib.exe"), "/nologo", f"/out:{lib}"] + objs
    else:
        lib = os.path.join(out, "libguest.a")
        if os.path.exists(lib):
            os.remove(lib)
        cmd = [os.path.join(LLVM, "llvm-ar.exe"), "rcs", lib] + objs
    rsp = os.path.join(out, "lib.rsp")
    with open(rsp, "w") as f:
        f.write("\n".join(f'"{x}"' for x in cmd[1:]))
    subprocess.run([cmd[0], f"@{rsp}"], check=True)
    with open(stamp, "w") as f:
        f.write(flags)
    print(f"built {os.path.relpath(lib, ROOT)} ({os.path.getsize(lib) >> 20} MiB) in {time.time() - t0:.0f}s")


if __name__ == "__main__":
    main()
