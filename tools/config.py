#!/usr/bin/env python3
"""The build's settings: toolchain.yml (where the toolchains, the game and the mods are)
and version.yml (the app's version).

toolchain.yml is looked for at the project root, or given with --toolchains. Copy
toolchain-example.yml to start one. Relative paths in it are relative to the file.

  python tools/config.py version    # prints the version from version.yml (used by the workflow)
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# XenonRecomp is used at this commit, with recomp/xenonrecomp.patch applied.
XENONRECOMP_COMMIT = "ddd128bcca99fe8bfbb99bea583c972351fa6ace"
XENONRECOMP_URL = "https://github.com/hedge-dev/XenonRecomp.git"
FFMPEG_TAG = "n9.1"
FFMPEG_URL = "https://github.com/FFmpeg/FFmpeg.git"

# (key in toolchain.yml, what it is, a file or folder that must be in it)
PATHS = {
    "game.iso": ("the US Xbox 360 disc image (.iso)", None),
    "game.tu3": ("Title Update 3 (TU3.zip, or the TU package itself)", None),
    "mods": ("the folder with HD UI's download", None),
    "prostreet.port": ("the ProStreet port's project folder", os.path.join("recomp", "prostreet.toml")),
    "prostreet.dlc": ("ProStreet's Energizer Pack", None),
    "toolchains.ios_sdk": ("the iPhoneOS SDK", "SDKSettings.json"),
    "toolchains.xenonrecomp": ("the XenonRecomp clone", "XenonRecomp"),
    "toolchains.ffmpeg": ("the FFmpeg clone", "configure"),
    "toolchains.llvm": ("LLVM's bin folder", "clang++.exe" if os.name == "nt" else "clang++"),
    "toolchains.visual_studio": ("the Visual Studio (Build Tools) folder", os.path.join("VC", "Auxiliary", "Build",
                                                                                         "vcvars64.bat")),
    "toolchains.git_bash": ("Git for Windows' bash.exe", None),
}
OPTIONAL = {"mods", "prostreet.port", "prostreet.dlc"}  # (without them the app is built without HD UI, without the ProStreet handling)


def _yaml(path):
    try:
        import yaml
    except ImportError:
        raise SystemExit("PyYAML is missing: pip install pyyaml")
    with open(path, encoding="utf-8") as f:
        return yaml.safe_load(f) or {}


class Toolchain:
    def __init__(self, path):
        self.file = os.path.abspath(path)
        self.data = _yaml(self.file)

    def get(self, key):
        v = self.data
        for part in key.split("."):
            v = v.get(part) if isinstance(v, dict) else None
        return v

    def path(self, key):
        """An absolute path from toolchain.yml, checked to exist."""
        what, inside = PATHS[key]
        v = self.get(key)
        if not v:
            raise SystemExit(f"{self.file}: '{key}' is not set ({what}); see toolchain-example.yml")
        p = os.path.normpath(os.path.join(os.path.dirname(self.file), os.path.expandvars(str(v))))
        if not os.path.exists(p):
            raise SystemExit(f"{self.file}: '{key}' is {p}, which doesn't exist ({what})")
        if inside and not os.path.exists(os.path.join(p, inside)):
            raise SystemExit(f"{self.file}: '{key}' is {p}, which has no {inside} ({what})")
        return p

    # The ones most scripts need.
    @property
    def llvm(self):
        return self.path("toolchains.llvm")

    @property
    def sdk(self):
        return self.path("toolchains.ios_sdk")

    @property
    def xenonrecomp(self):
        return self.path("toolchains.xenonrecomp")

    @property
    def vcvars(self):
        return os.path.join(self.path("toolchains.visual_studio"), "VC", "Auxiliary", "Build", "vcvars64.bat")


def add_argument(ap):
    ap.add_argument("--toolchains", metavar="toolchain.yml",
                    help="the toolchain file (default: toolchain.yml at the project root)")


def load(path=None):
    path = path or os.path.join(ROOT, "toolchain.yml")
    if not os.path.isfile(path):
        raise SystemExit(f"{path} not found: copy toolchain-example.yml to toolchain.yml and fill it in, "
                         "or pass --toolchains <file>")
    return Toolchain(path)


VERSION_RE = re.compile(r"^\d+(\.\d+){0,2}(-\d+)?$")  # "0.1.3", or "0.1.3-1" for a test build of it


def version(override=None):
    """--version if given, else version.yml's."""
    v = override
    if v is None:
        path = os.path.join(ROOT, "version.yml")
        if not os.path.isfile(path):
            raise SystemExit("no version: add version.yml ('version: 1.2.3') or pass --version")
        v = _yaml(path).get("version")
        if v is None:
            raise SystemExit(f"{path} has no 'version:'")
    v = str(v).strip()
    if not VERSION_RE.match(v):
        raise SystemExit(f"version '{v}' must be one to three numbers separated by dots, like 0.1.0 (or 0.1.0-1)")
    return v


def vc_env(tc, extra_path=()):
    """The environment of Visual Studio's x64 command prompt, with LLVM first on PATH."""
    import subprocess
    out = subprocess.run(f'"{tc.vcvars}" >nul && set', shell=True, capture_output=True, text=True).stdout
    e = dict(os.environ)
    for line in out.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            e[k.upper()] = v  # (os.environ's keys are upper case on Windows; set prints "Path")
    e["PATH"] = os.pathsep.join([tc.llvm, *extra_path, e.get("PATH", "")])
    return e


if __name__ == "__main__":
    if sys.argv[1:] == ["version"]:
        print(version())
    else:
        raise SystemExit("usage: python tools/config.py version")
