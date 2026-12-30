#!/usr/bin/env python3
"""Builds the IPA, from the game's disc to an unsigned Undercover-<version>.ipa in builds/.

  python tools/build_ipa.py [--toolchains <toolchain.yml>] [--version <x.y.z>]

toolchain.yml (at the project root unless --toolchains) says where the toolchains, the
game and the mods are: see toolchain-example.yml and docs/BUILD.md. The version is
--version's, else version.yml's.

Each step is skipped while what it makes is newer than what it reads:
  1. XenonRecomp: recomp/xenonrecomp.patch applied to the clone, then built
  2. out/xexdump.exe and out/xexpatch.exe (tools/xexdump)
  3. tools/tu3.py: the disc's default.xex with Title Update 3 applied
  4. tools/recomp.py: the game's code recompiled to C++ (out/recomp/ppc)
  5. tools/build_guest.py: that code compiled for arm64 (out/guest/ios/libguest.a)
  6. tools/build_ffmpeg.py: FFmpeg's XMA decoder (out/ffmpeg/ios/libffxma.a)
  7. tools/gen_hdui.py: HD UI's packs, from its download (out/mods/app)
  8. tools/gen_prostreet.py: the ProStreet handling, from ProStreet's own files (out/prostreet)
  9. the app (src/), linked with those, and packed into the IPA
"""
import argparse
import concurrent.futures as cf
import glob
import hashlib
import json
import os
import plistlib
import shutil
import subprocess
import sys
import time
import zipfile

import config
import gen_hdui
import gen_prostreet

ROOT = config.ROOT
MIN_IOS = "18.0"  # (Game Mode, iOS 18: iOS only grants it to apps built for 18 or later)
TARGET = f"arm64-apple-ios{MIN_IOS}"
CPU = "apple-a12"  # (the oldest CPU iOS 18 runs on; clang's default for iOS is the A7's ARMv8.0)
BUNDLE_ID = "com.undercover.ios"
APP = "Undercover"
FRAMEWORKS = ["UIKit", "Foundation", "QuartzCore", "CoreGraphics", "UniformTypeIdentifiers", "Metal", "MetalFX", "GameController", "CoreMotion", "CoreHaptics", "AudioToolbox", "AVFAudio", "Photos"]
SOURCES = ["src/core", "src/app", "src/runtime", "src/runtime/mw", "src/runtime/prostreet", "src/modbuild", "src/gpu", "src/gpu/metal"]
FFMPEG_LIB = os.path.join(ROOT, "out", "ffmpeg", "ios", "libffxma.a")
GUEST_LIB = os.path.join(ROOT, "out", "guest", "ios", "libguest.a")
PATCH = os.path.join(ROOT, "recomp", "xenonrecomp.patch")
PROSTREET = os.path.join(ROOT, "out", "prostreet")
MOD_FILES = ["hdui.pak", "buttons_xbox.pak", "buttons_ps.pak"]  # (tools/gen_hdui.py; the overhauls are built on the device, src/modbuild)
EXE = ".exe" if os.name == "nt" else ""


def runtime_paths(tc):
    """Third-party sources the runtime's XEX loader uses (decrypt/decompress), and the include folders."""
    xr = tc.xenonrecomp
    tp = os.path.join(xr, "thirdparty")
    extra = [os.path.join(xr, "XenonUtils", f) for f in ("xex.cpp", "image.cpp", "xex_patcher.cpp",
                                                          "memory_mapped_file.cpp")] + [
        os.path.join(tp, "libmspack", "libmspack", "mspack", "lzxd.c"), os.path.join(tp, "tiny-AES-c", "aes.c")]
    includes = [tc.path("toolchains.ffmpeg"), os.path.join(ROOT, "out", "ffmpeg", "ios"),
                os.path.join(ROOT, "out", "recomp", "ppc"), os.path.join(xr, "XenonUtils"),
                os.path.join(tp, "simde"), os.path.join(tp, "TinySHA1"), os.path.join(tp, "tiny-AES-c"),
                os.path.join(tp, "libmspack", "libmspack", "mspack")]
    return extra, includes


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        sys.stderr.write(" ".join(cmd) + "\n" + r.stdout + r.stderr)
        raise SystemExit(f"command failed: {os.path.basename(cmd[0])}")
    return r.stdout + r.stderr


def compile_one(clang, sdk, src, obj, opt, includes, third_party):
    if src.endswith(".c"):
        cmd = [clang, f"--target={TARGET}", f"-mcpu={CPU}", "-isysroot", sdk, "-x", "c", opt, "-g0", "-w"]
    else:
        lang = "objective-c++" if src.endswith(".mm") else "c++"
        cmd = [clang, f"--target={TARGET}", f"-mcpu={CPU}", "-isysroot", sdk, "-x", lang, "-std=c++20", opt, "-g0",
               "-fobjc-arc", "-fvisibility=hidden", "-DNOMINMAX"]
        cmd += ["-w"] if third_party else ["-Wall", "-Wno-unused-function", "-Wno-deprecated-declarations",
                                          "-Wno-asm-operand-widths"]
    cmd += [f"-I{i}" for i in includes] + ["-c", src, "-o", obj]
    out = run(cmd)
    return src, out


def make_icons(app_dir):
    src = os.path.join(ROOT, "assets", "icon.png")
    if not os.path.exists(src):
        print("warning: assets/icon.png missing, building without an icon")
        return []
    from PIL import Image

    img = Image.open(src).convert("RGBA")
    flat = Image.new("RGB", img.size, (0x1E, 0x1E, 0x1E))
    flat.paste(img, mask=img.split()[3])  # iOS icons must be opaque
    sizes = {"AppIcon60x60@2x.png": 120, "AppIcon60x60@3x.png": 180, "AppIcon76x76@2x~ipad.png": 152}
    for name, px in sizes.items():
        flat.resize((px, px), Image.LANCZOS).save(os.path.join(app_dir, name))
    return ["AppIcon60x60", "AppIcon76x76"]


def info_plist(version, icons):
    p = {
        "CFBundleDevelopmentRegion": "en",
        "CFBundleDisplayName": APP,
        "CFBundleExecutable": APP,
        "CFBundleIdentifier": BUNDLE_ID,
        "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleName": APP,
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": version,
        "CFBundleVersion": version.replace("-", "."),  # (numbers and dots only)
        "CFBundleSupportedPlatforms": ["iPhoneOS"],
        "DTPlatformName": "iphoneos",
        "DTSDKName": "iphoneos27.2",
        "MinimumOSVersion": MIN_IOS,
        "LSRequiresIPhoneOS": True,
        "UIDeviceFamily": [1, 2],
        "UIRequiredDeviceCapabilities": ["arm64", "metal"],
        "UIFileSharingEnabled": True,             # app root visible in Files
        "LSSupportsOpeningDocumentsInPlace": True,
        "UISupportsDocumentBrowser": False,
        "NSPhotoLibraryAddUsageDescription": "Photos you take in the game's Photo Mode are saved to Photos.",
        "UIApplicationSupportsIndirectInputEvents": True,
        # Game Mode (iOS 18+): iOS turns it on for games, which a sideloaded app
        # can only declare here (there is no App Store category to go by).
        "LSApplicationCategoryType": "public.app-category.racing-games",
        "GCSupportsGameMode": True,
        "LSSupportsGameMode": True,
        "UIRequiresFullScreen": True,  # (Game Mode is for a game filling the screen)
        "CADisableMinimumFrameDurationOnPhone": True,  # (ProMotion: up to 120 Hz, for the 40 and 120 fps frame rates)
        "UIStatusBarStyle": "UIStatusBarStyleLightContent",
        "UIUserInterfaceStyle": "Dark",
        "UILaunchScreen": {},
        "UISupportedInterfaceOrientations": [
            "UIInterfaceOrientationPortrait",
            "UIInterfaceOrientationLandscapeLeft",
            "UIInterfaceOrientationLandscapeRight",
        ],
        "UISupportedInterfaceOrientations~ipad": [
            "UIInterfaceOrientationPortrait",
            "UIInterfaceOrientationPortraitUpsideDown",
            "UIInterfaceOrientationLandscapeLeft",
            "UIInterfaceOrientationLandscapeRight",
        ],
        "UIApplicationSceneManifest": {
            "UIApplicationSupportsMultipleScenes": False,
            "UISceneConfigurations": {
                "UIWindowSceneSessionRoleApplication": [
                    {"UISceneConfigurationName": "Default", "UISceneDelegateClassName": "PSSceneDelegate"}
                ]
            },
        },
    }
    if icons:
        p["CFBundleIcons"] = {"CFBundlePrimaryIcon": {"CFBundleIconFiles": [icons[0]]}}
        p["CFBundleIcons~ipad"] = {"CFBundlePrimaryIcon": {"CFBundleIconFiles": icons}}
    return p


# ---- Steps ----

def signature(*paths):
    """What a step read: small files by their contents, big ones (and folders' files) by size and time."""
    sig = []
    for p in paths:
        files = sorted(os.path.join(r, f) for r, _, fs in os.walk(p) for f in fs) if os.path.isdir(p) else [p]
        for f in files:
            st = os.stat(f)
            if st.st_size < (4 << 20):
                sig.append([f, hashlib.sha1(open(f, "rb").read()).hexdigest()])
            else:
                sig.append([f, st.st_size, int(st.st_mtime)])
    return sig


def up_to_date(stamp, sig, *outputs):
    return all(os.path.exists(o) for o in outputs) and os.path.exists(stamp) and json.load(open(stamp)) == sig


def write_stamp(stamp, sig):
    os.makedirs(os.path.dirname(stamp), exist_ok=True)
    with open(stamp, "w") as f:
        json.dump(sig, f)


def step(n, title):
    print(f"\n== {n}/9 {title}", flush=True)


def tool(script, tc, *args):
    """Runs one of tools/*.py with the same toolchain file."""
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", script), "--toolchains", tc.file, *args])
    if r.returncode:
        raise SystemExit(f"{script} failed")


def git(cwd, *args, check=True):
    r = subprocess.run(["git", "-C", cwd, *args], capture_output=True, text=True)
    if check and r.returncode:
        raise SystemExit(f"git {' '.join(args)} failed in {cwd}:\n{r.stdout}{r.stderr}")
    return r


def xenonrecomp(tc):
    xr = tc.xenonrecomp
    if git(xr, "rev-parse", "HEAD", check=False).returncode:
        raise SystemExit(f"{xr} is not a git clone of {config.XENONRECOMP_URL}")
    head = git(xr, "rev-parse", "HEAD").stdout.strip()
    if head != config.XENONRECOMP_COMMIT:
        raise SystemExit(f"XenonRecomp is at {head[:7]}; this build needs {config.XENONRECOMP_COMMIT[:7]} "
                         f"(git -C \"{xr}\" checkout {config.XENONRECOMP_COMMIT[:7]})")
    if not os.listdir(os.path.join(xr, "thirdparty", "simde")):
        print("getting XenonRecomp's submodules")
        git(xr, "submodule", "update", "--init", "--recursive")
    if git(xr, "apply", "--reverse", "--check", PATCH, check=False).returncode == 0:
        print("recomp/xenonrecomp.patch is applied")
    elif git(xr, "apply", "--check", PATCH, check=False).returncode == 0:
        git(xr, "apply", PATCH)
        print("applied recomp/xenonrecomp.patch")
    else:
        raise SystemExit(f"recomp/xenonrecomp.patch doesn't apply to {xr}: it has other changes "
                         "(git checkout . there to drop them)")
    build = os.path.join(xr, "build")
    exes = [os.path.join(build, d, d + EXE) for d in ("XenonAnalyse", "XenonRecomp")]
    stamp = os.path.join(build, "undercover.stamp")
    sig = signature(PATCH)
    if up_to_date(stamp, sig, *exes):
        print("XenonRecomp is built")
        return
    vs = tc.path("toolchains.visual_studio")
    cmake_dir = os.path.join(vs, "Common7", "IDE", "CommonExtensions", "Microsoft", "CMake")
    env = config.vc_env(tc, [os.path.join(cmake_dir, "CMake", "bin"), os.path.join(cmake_dir, "Ninja")])
    cmake = shutil.which("cmake", path=env["PATH"]) or "cmake"
    print("building XenonRecomp", flush=True)
    run([cmake, "-S", xr, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=clang-cl",
         "-DCMAKE_CXX_COMPILER=clang-cl", "-DXENON_RECOMP_TARGET_APPLE=ON"], env=env)
    run([cmake, "--build", build, "--target", "XenonAnalyse", "XenonRecomp"], env=env)
    write_stamp(stamp, sig)


def xex_tools(tc):
    """xexpatch applies TU3's patch to default.xex, xexdump writes its decrypted image."""
    xr = tc.xenonrecomp
    libs = [os.path.join(xr, "build", "XenonUtils", "XenonUtils.lib"),
            os.path.join(xr, "build", "thirdparty", "disasm", "disasm.lib")]
    env = None
    for name in ("xexdump", "xexpatch"):
        src = os.path.join(ROOT, "tools", "xexdump", name + ".cpp")
        exe = os.path.join(ROOT, "out", name + EXE)
        if os.path.exists(exe) and os.path.getmtime(exe) > max(os.path.getmtime(p) for p in [src] + libs):
            continue
        env = env or config.vc_env(tc)
        obj_dir = os.path.join(ROOT, "out", "obj", "tools") + os.sep
        os.makedirs(obj_dir, exist_ok=True)
        run([os.path.join(tc.llvm, "clang-cl.exe"), "/nologo", "/std:c++20", "/O2", "/EHsc", "-Wno-everything",
             "/DNOMINMAX", f"/I{os.path.join(xr, 'XenonUtils')}", f"/I{os.path.join(xr, 'thirdparty', 'simde')}",
             src, *libs, f"/Fe{exe}", f"/Fo{obj_dir}"], env=env)
        print(f"built out/{name}{EXE}")


def title_update(tc):
    out = os.path.join(ROOT, "out", "private", "tu3")
    stamp = os.path.join(out, "tu3.stamp")
    sig = signature(tc.path("game.iso"), tc.path("game.tu3"), os.path.join(ROOT, "out", "xexpatch" + EXE))
    if up_to_date(stamp, sig, os.path.join(out, "default.xex"), os.path.join(out, "image.bin")):
        print("out/private/tu3 is up to date")
        return
    for f in ("default.xex", "image.bin"):  # (recomp.py makes image.bin when it's missing)
        if os.path.exists(os.path.join(out, f)):
            os.remove(os.path.join(out, f))
    tool("tu3.py", tc)
    write_stamp(stamp, sig)


def recompile(tc):
    out = os.path.join(ROOT, "out", "recomp")
    stamp = os.path.join(out, "recomp.stamp")
    xr_build = os.path.join(tc.xenonrecomp, "build")
    sig = signature(os.path.join(ROOT, "recomp", "undercover.toml"),
                    os.path.join(ROOT, "recomp", "manual_switch_tables.toml"), PATCH,
                    *(os.path.join(ROOT, "tools", f) for f in ("recomp.py", "find_code_pointers.py",
                                                               "find_inline_switches.py")),
                    os.path.join(ROOT, "out", "private", "tu3", "default.xex"),
                    *(os.path.join(xr_build, d, d + EXE) for d in ("XenonAnalyse", "XenonRecomp")))
    if up_to_date(stamp, sig, os.path.join(out, "ppc", "ppc_func_mapping.cpp")):
        print("out/recomp/ppc is up to date")
        return
    if os.path.exists(stamp):
        os.remove(stamp)
    tool("recomp.py", tc)
    write_stamp(stamp, sig)


def main():
    ap = argparse.ArgumentParser(description="Builds builds/Undercover-<version>.ipa.")
    config.add_argument(ap)
    ap.add_argument("--version", help="the app's version (default: version.yml's)")
    ap.add_argument("--opt", default="-O2", help="the app's optimisation level (default -O2)")
    a = ap.parse_args()
    version = config.version(a.version)
    tc = config.load(a.toolchains)
    for key in config.PATHS:  # (all of them now, rather than an hour in)
        if key not in config.OPTIONAL or tc.get(key):
            tc.path(key)
    hd_ui = bool(tc.get("mods"))
    if hd_ui:
        gen_hdui.find_mod(tc.path("mods"))
    prostreet = bool(tc.get("prostreet.port") and tc.get("prostreet.dlc"))
    if prostreet:
        gen_prostreet.find(tc)
    clang = os.path.join(tc.llvm, "clang++" + EXE)
    t0 = time.time()
    print(f"Undercover {version}, with {tc.file}")

    step(1, "XenonRecomp")
    xenonrecomp(tc)
    step(2, "xexdump and xexpatch")
    xex_tools(tc)
    step(3, "Title Update 3")
    title_update(tc)
    step(4, "recompiling the game's code")
    recompile(tc)
    step(5, "compiling the recompiled code")
    tool("build_guest.py", tc, "--target", "ios")
    step(6, "FFmpeg's XMA decoder")
    tool("build_ffmpeg.py", tc, "--target", "ios")
    step(7, "HD UI")
    if hd_ui:
        tool("gen_hdui.py", tc)
    else:
        print("left out: 'mods' isn't set in the toolchain file")
    step(8, "ProStreet handling")
    if prostreet:
        tool("gen_prostreet.py", tc)
    else:
        print("left out: 'prostreet' isn't set in the toolchain file")
    step(9, "the app")
    builds_dir = os.path.join(ROOT, "builds")
    os.makedirs(builds_dir, exist_ok=True)
    extra, includes = runtime_paths(tc)

    obj_dir = os.path.join(ROOT, "out", "obj")
    os.makedirs(obj_dir, exist_ok=True)
    srcs = []
    for d in SOURCES:
        for f in sorted(os.listdir(os.path.join(ROOT, d))):
            if f.endswith((".cpp", ".mm")):
                srcs.append(os.path.join(ROOT, d, f))
    if prostreet:
        extra += [os.path.join(PROSTREET, f) for f in sorted(os.listdir(PROSTREET)) if f.endswith(".cpp")]
        includes += [PROSTREET, os.path.join(ROOT, "src", "runtime", "prostreet")]
    srcs += extra
    objs = []
    with cf.ThreadPoolExecutor(os.cpu_count()) as ex:
        futs = []
        for s in srcs:
            o = os.path.join(obj_dir, os.path.basename(os.path.dirname(s)) + "_" + os.path.basename(s) + ".o")
            objs.append(o)
            futs.append(ex.submit(compile_one, clang, tc.sdk, s, o, a.opt, includes, s in extra))
        for f in futs:
            src, out = f.result()
            if out.strip():
                print(out.strip())

    stage = os.path.join(ROOT, "out", "Payload")
    shutil.rmtree(stage, ignore_errors=True)
    app_dir = os.path.join(stage, f"{APP}.app")
    os.makedirs(app_dir)
    exe = os.path.join(app_dir, APP)
    link = [clang, f"--target={TARGET}", "-isysroot", tc.sdk, "-fuse-ld=lld", "-fobjc-arc", "-dead_strip",
            "-o", exe] + objs + [GUEST_LIB, FFMPEG_LIB, "-lz"]
    for fw in FRAMEWORKS:
        link += ["-framework", fw]
    out = run(link)
    if out.strip():
        print(out.strip())

    icons = make_icons(app_dir)
    assets = os.path.join(ROOT, "assets")
    for name in ("hero.png", "director-hero.png", "reformed-hero.png", "uce-hero.png"):  # the launcher's hero image, and an overhaul's
        shutil.copy(os.path.join(assets, name), app_dir)
    if os.path.exists(os.path.join(assets, "touch-normal.jpg")):  # behind the touch controls in "Edit Positions"
        shutil.copy(os.path.join(assets, "touch-normal.jpg"), app_dir)
    # the shaders and pipelines the game uses, built at its first start (tools/pipeline_list.py)
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "pipeline_list.py"), "build"], check=True)
    shutil.copy(os.path.join(ROOT, "out", "pipelines.bin"), app_dir)
    for name in MOD_FILES if hd_ui else ():
        shutil.copy(os.path.join(ROOT, "out", "mods", "app", name), app_dir)
    if prostreet:
        shutil.copy(os.path.join(PROSTREET, "prostreet.dat"), app_dir)
    for svg in glob.glob(os.path.join(assets, "icons", "*.svg")):  # the touch controls' icons
        shutil.copy(svg, os.path.join(app_dir, os.path.basename(svg)))
    with open(os.path.join(app_dir, "Info.plist"), "wb") as f:
        plistlib.dump(info_plist(version, icons), f, fmt=plistlib.FMT_BINARY)
    with open(os.path.join(app_dir, "PkgInfo"), "w") as f:
        f.write("APPL????")

    ipa = os.path.join(builds_dir, f"{APP}-{version}.ipa")
    with zipfile.ZipFile(ipa, "w", zipfile.ZIP_DEFLATED) as z:
        for root, _, files in os.walk(stage):
            for fn in files:
                full = os.path.join(root, fn)
                arc = "Payload/" + os.path.relpath(full, stage).replace(os.sep, "/")
                zi = zipfile.ZipInfo.from_file(full, arc)
                zi.compress_type = zipfile.ZIP_DEFLATED
                zi.external_attr = ((0o100755 if full == exe else 0o100644) << 16)
                with open(full, "rb") as fh:
                    z.writestr(zi, fh.read())
    print(f"\nbuilt {os.path.relpath(ipa, ROOT)} ({os.path.getsize(ipa) // 1024} KiB) in {time.time() - t0:.0f}s")


if __name__ == "__main__":
    main()
