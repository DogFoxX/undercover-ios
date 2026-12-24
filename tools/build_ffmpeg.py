#!/usr/bin/env python3
"""Build the slice of FFmpeg the app needs, as a static library: the XMA decoder for the game's sounds, and the MP3
decoder for those of the mods (src/modbuild/sounds.cpp).

  python tools/build_ffmpeg.py --target ios   # -> out/ffmpeg/ios/libffxma.a
  python tools/build_ffmpeg.py --target win   # -> out/ffmpeg/win/ffxma.lib

Source: the FFmpeg clone of toolchain.yml (FFmpeg n9.1, LGPL 2.1+). FFmpeg's own configure runs
once per target (in Git Bash) with every component disabled except the xma1, xma2
and mp3 decoders, to produce config.h. There is no make on this machine, so this
script reads the object lists from FFmpeg's Makefiles, keeps the ones the
configuration enables, and compiles them with our LLVM.

The XMA decoder (wmaprodec.c) is compiled from a changed copy, made in the build
folder (PATCHES below); the clone stays as it is.
"""
import argparse
import concurrent.futures as cf
import os
import re
import subprocess
import sys

import config

ROOT = config.ROOT
# Set from toolchain.yml in main().
SRC = LLVM = SDK = BASH = None
TC = None
LIBS = ("libavutil", "libavcodec")

COMMON_FLAGS = ["--disable-everything", "--enable-decoder=xma1,xma2,mp3float", "--disable-programs", "--disable-doc",
                "--disable-network", "--disable-avdevice", "--disable-avformat", "--disable-swscale",
                "--disable-swresample", "--disable-avfilter", "--disable-asm", "--disable-autodetect",
                "--disable-debug", "--enable-static", "--disable-shared", "--pkg-config=true"]


# FFmpeg decodes files: it keeps samples back until it is told the file has ended,
# and drops what an encoder put at the start. The console's decoder hands over 512
# samples for every frame, as it comes to them, and the game counts on all of them.
PATCHES = {"libavcodec/wmaprodec.c": [
    # The last 4096 samples were kept until the end of the stream.
    ("""        if (!eof && avpkt->size)
            nb_samples -= FFMIN(nb_samples, 4096);
""", "", 1),
    # The first frame was dropped, and 64 samples more.
    ("    s->skip_frame = 1; /* skip first frame */", "    s->skip_frame = 0;", 1),
    ("    s->eof_done = 0;\n    s->skip_frame = 1;", "    s->eof_done = 0;\n    s->skip_frame = 0;", 1),
    # A flushed decoder starts the next sound just as a new one does.
    ("    for (i = 0; i < s->nb_channels; i++)\n        memset(s->channel[i].out, 0, s->samples_per_frame *\n",
     "    for (i = 0; i < s->nb_channels; i++)\n        s->channel[i].prev_block_len = s->samples_per_frame;\n"
     "    for (i = 0; i < s->nb_channels; i++)\n        memset(s->channel[i].out, 0, s->samples_per_frame *\n", 1),
    ("        avctx->internal->skip_samples = 64;\n", "", 2),
    # A context has one stream of one or two channels: room for 8 of 8 made a decoder
    # 5.6 MiB, and slow to make.
    ("#define WMAPRO_MAX_CHANNELS    8 ", "#define WMAPRO_MAX_CHANNELS    2 ", 1),
    ("#define XMA_MAX_STREAMS         8\n", "#define XMA_MAX_STREAMS         1\n", 1),
    # The end of a sound: the half frame that still waits for the next one.
    ("""/**
 *@brief wmapro decoder
 */
""", """void uc_xma_tail(AVCodecContext *avctx, int ch, float *out);
void uc_xma_tail(AVCodecContext *avctx, int ch, float *out)
{
    XMADecodeCtx *s = avctx->priv_data;
    memcpy(out, s->xma[0].channel[ch].out, 256 * sizeof(*out));
}

/**
 *@brief wmapro decoder
 */
""", 1),
]}


def patched(build):
    """Writes the changed copies (only if they differ: their time decides what is compiled again)."""
    for name, changes in PATCHES.items():
        text = open(os.path.join(SRC, name), encoding="utf-8").read()
        for old, new, count in changes:
            if text.count(old) != count:
                raise SystemExit(f"{name}: expected {count} of this, found {text.count(old)}:\n{old}")
            text = text.replace(old, new)
        path = os.path.join(build, "patched", name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        if not os.path.exists(path) or open(path, encoding="utf-8").read() != text:
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                f.write(text)


def posix(p):
    p = os.path.abspath(p).replace("\\", "/")
    return "/" + p[0].lower() + p[2:] if re.match(r"^[A-Za-z]:", p) else p


def vc_env():
    return config.vc_env(TC)


def configure(target, build):
    os.makedirs(os.path.join(build, "..", "tmp"), exist_ok=True)
    if target == "ios":
        sdk = SDK.replace("\\", "/")
        flags = ["--enable-cross-compile", "--target-os=darwin", "--arch=aarch64", "--cc=clang", "--host-cc=clang",
                 "--ar=llvm-ar", "--nm=llvm-nm", "--ranlib=llvm-ranlib", "--strip=llvm-strip",
                 f"--extra-cflags='--target=arm64-apple-ios17.0 -isysroot {sdk}'",
                 f"--extra-ldflags='--target=arm64-apple-ios17.0 -isysroot {sdk} -fuse-ld=lld'"]
    else:
        flags = ["--toolchain=msvc", "--cc=clang-cl", "--cxx=clang-cl", "--ld=lld-link", "--ar=llvm-lib",
                 "--nm=llvm-nm", "--target-os=win64", "--arch=x86_64", "--extra-cflags=-MT"]
    script = (f'export TMPDIR="{posix(os.path.join(build, "..", "tmp"))}"; '
              f'export PATH="{posix(LLVM)}:$PATH"; cd "{posix(build)}" && '
              f'"{posix(SRC)}/configure" ' + " ".join(flags + COMMON_FLAGS) + " > configure.out 2>&1")
    e = vc_env() if target == "win" else dict(os.environ)
    r = subprocess.run([BASH, "-c", script], env=e)
    if r.returncode or not os.path.exists(os.path.join(build, "config.h")):
        raise SystemExit(f"configure failed; see {build}/configure.out and ffbuild/config.log")


def enabled_vars(build):
    yes = set()
    with open(os.path.join(build, "ffbuild", "config.mak")) as f:
        for line in f:
            m = re.match(r"^([A-Z0-9_]+)=yes\s*$", line)  # "!X=yes" lines are the disabled ones
            if m:
                yes.add(m.group(1))
    return yes


def makefile_objects(path, yes):
    """Objects a Makefile adds to OBJS for this configuration (C sources only)."""
    if not os.path.exists(path):
        return []
    text = open(path).read().replace("\\\n", " ")
    objs = []
    for line in text.splitlines():
        m = re.match(r"^\s*OBJS(-\$\(([A-Z0-9_]+)\))?\s*\+?=\s*(.*)$", line)
        if not m:
            continue
        if m.group(2) and m.group(2) not in yes:
            continue
        objs += [o for o in m.group(3).split() if o.endswith(".o") and "$" not in o]
    return objs


def sources(build, yes):
    out = []
    for lib in LIBS:
        mk = os.path.join(SRC, lib, "Makefile")
        objs = makefile_objects(mk, yes)
        text = open(mk).read()
        for inc in re.findall(r"^include \$\(SRC_PATH\)/(\S+)", text, re.M):
            objs += makefile_objects(os.path.join(SRC, inc), yes)
        for o in dict.fromkeys(objs):
            if o.startswith("../compat/"):
                continue
            for d in (os.path.join(build, "patched", lib), os.path.join(build, lib), os.path.join(SRC, lib)):
                c = os.path.join(d, o[:-2] + ".c")
                if os.path.exists(c):
                    out.append((lib, c))
                    break
    return out


def cflags(build, target):
    mak = open(os.path.join(build, "ffbuild", "config.mak")).read()
    get = lambda k: re.search(rf"^{k}=(.*)$", mak, re.M).group(1)
    cpp = get("CPPFLAGS").replace("$(SRC_PATH)", SRC.replace("\\", "/"))
    flags = [f for f in (cpp + " " + get("CFLAGS")).split() if not f.startswith(("-W", "-options"))]
    flags = [f for f in flags if not (target == "win" and f in ("-MD", "-MDd"))]
    return flags + ["-w", "-DHAVE_AV_CONFIG_H", f"-I{build}", f"-I{SRC}"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", choices=("ios", "win"), required=True)
    ap.add_argument("--reconfigure", action="store_true")
    config.add_argument(ap)
    a = ap.parse_args()
    global SRC, LLVM, SDK, BASH, TC
    TC = config.load(a.toolchains)
    SRC, LLVM, BASH = TC.path("toolchains.ffmpeg"), TC.llvm, TC.path("toolchains.git_bash")
    SDK = TC.sdk if a.target == "ios" else None
    build = os.path.join(ROOT, "out", "ffmpeg", a.target)
    os.makedirs(build, exist_ok=True)
    objdir, made = os.path.join(build, "obj"), os.path.join(build, "configured.txt")
    os.makedirs(objdir, exist_ok=True)
    if a.reconfigure or not os.path.exists(made) or open(made).read() != " ".join(COMMON_FLAGS):
        for f in os.listdir(objdir):  # compiled for another configuration
            os.remove(os.path.join(objdir, f))
        configure(a.target, build)
        with open(made, "w") as f:
            f.write(" ".join(COMMON_FLAGS))
    ver = os.path.join(build, "libavutil", "ffversion.h")  # made by make in a normal build
    if not os.path.exists(ver):
        os.makedirs(os.path.dirname(ver), exist_ok=True)
        with open(ver, "w") as f:
            f.write('#ifndef AVUTIL_FFVERSION_H\n#define AVUTIL_FFVERSION_H\n#define FFMPEG_VERSION "n9.1"\n#endif\n')
    yes = enabled_vars(build)
    patched(build)
    srcs = sources(build, yes)
    flags = cflags(build, a.target)
    e = vc_env() if a.target == "win" else dict(os.environ)
    cc = os.path.join(LLVM, "clang-cl.exe" if a.target == "win" else "clang.exe")
    jobs, objs = [], []
    for lib, src in srcs:
        obj = os.path.join(objdir, lib + "_" + os.path.basename(src)[:-2] + (".obj" if a.target == "win" else ".o"))
        objs.append(obj)
        if os.path.exists(obj) and os.path.getmtime(obj) > os.path.getmtime(src):
            continue
        inc = []  # not -I<lib>: libavutil/time.h would hide the system <time.h>
        if "patched" in os.path.relpath(src, build).replace("\\", "/").split("/"):  # its #include "..." are in the clone
            quote = f"-iquote{os.path.join(SRC, lib)}"
            inc = [f"/clang:{quote}" if a.target == "win" else quote]
        if a.target == "win":
            jobs.append([cc, "/nologo", "/c", "/O2", "/MT"] + flags + inc + [src, f"/Fo{obj}"])
        else:
            jobs.append([cc] + flags + inc + ["-c", src, "-o", obj])
    failed = False
    with cf.ThreadPoolExecutor(os.cpu_count()) as ex:
        for cmd, r in zip(jobs, ex.map(lambda c: subprocess.run(c, capture_output=True, text=True, env=e), jobs)):
            if r.returncode:
                failed = True
                print(" ".join(cmd[-3:]), "\n", (r.stdout + r.stderr)[:2000])
    if failed:
        return 1
    lib = os.path.join(build, "ffxma.lib" if a.target == "win" else "libffxma.a")
    if os.path.exists(lib):
        os.remove(lib)
    if a.target == "win":
        cmd = [os.path.join(LLVM, "llvm-lib.exe"), "/nologo", f"/OUT:{lib}"] + objs
    else:
        cmd = [os.path.join(LLVM, "llvm-ar.exe"), "rcs", lib] + objs
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        print(r.stdout + r.stderr)
        return 1
    print(f"built {lib} ({len(objs)} objects)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
