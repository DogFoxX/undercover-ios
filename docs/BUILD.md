# Building the IPA

The IPA is built on Windows, without a Mac. The build recompiles the game from your own
copy of it, so it needs the game's disc image and Title Update 3 as well as the toolchains, and HD UI's download
if the app is to have that mod.
[HOW_IT_WORKS.md](HOW_IT_WORKS.md) explains what each step does.

## 1. Install the tools

| Tool                                                                                 | Notes                                                                                                                               |
| ------------------------------------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------------------------- |
| Windows 10 or 11, x64                                                                |                                                                                                                                     |
| [Python](https://www.python.org/) 3.10 or newer                                      | then `pip install pillow pyyaml`                                                                                                    |
| [LLVM](https://github.com/llvm/llvm-project/releases)                                | clang and lld; tested with 23.1                                                                                                     |
| [Visual Studio Build Tools](https://visualstudio.microsoft.com/downloads/) 2026 (18) | the "Desktop development with C++" workload, with CMake. It builds XenonRecomp and the two small tools that read the game's program |
| [Git for Windows](https://git-scm.com/)                                              | `git` on PATH; its `bash.exe` runs FFmpeg's configure                                                                               |

## 2. Get the toolchains

Put them anywhere; `toolchain/` in the project folder is ignored by git, so it is a good
place.

**XenonRecomp**, at the commit this project's patch is for, with its submodules. The build
applies `recomp/xenonrecomp.patch` to it and builds it.

```powershell
git clone --recursive https://github.com/hedge-dev/XenonRecomp.git toolchain/XenonRecomp
```

```powershell
git -C toolchain/XenonRecomp checkout ddd128b
```

```powershell
git -C toolchain/XenonRecomp submodule update --init --recursive
```

**FFmpeg** n9.1. Only its XMA and MP3 decoders are built.

```powershell
git clone --depth 1 --branch n9.1 https://github.com/FFmpeg/FFmpeg.git toolchain/ffmpeg
```

**The iPhoneOS SDK** (27.2), from Xcode. Download `Xcode_27.2.xip` from
[Apple's developer downloads](https://developer.apple.com/download/all/) (an Apple account
is enough), then take the SDK out of it:

```powershell
python tools/extract_sdk.py Xcode_27.2.xip toolchain/sdk
```

That makes `toolchain/sdk/iPhoneOS27.2.sdk`.

## 3. The game, HD UI and ProStreet

- **The disc image**: the US Xbox 360 disc of Need for Speed Undercover as an `.iso` (Title ID
  `45410876`, Media ID `37D3322A`), dumped from your own disc.
- **Title Update 3**: `TU3.zip` with the title-update packages, or just the package for the
  US disc.
- **A mods folder** (optional) with the download of
  [HD UI](https://github.com/Gxbbykko/Undercover-HD-User-Interface-Package), its zip as it comes. The build makes it into
  the app's packs. No part of it is in this repo; `assets/mods/` is ignored by git, so it is a good place. Other
  files in the folder are left alone.
- **Need for Speed ProStreet** (optional), for the app's ProStreet handling: the
  [ProStreet port](https://github.com/DogFoxX/prostreet-ios)'s folder with its IPA built once, which leaves ProStreet's
  recompiled code there (its source is needed too: the numbers of Noob's Handling, Sharp Driving and the Centered Hood Cam are in it), and ProStreet's Energizer
  Pack DLC, whose database has all the cars. Both are only read. This repo
  has just a list of addresses and names (`recomp/prostreet_handling.json`), nothing of ProStreet's code or data.

## 4. toolchain.yml

Copy `toolchain-example.yml` to `toolchain.yml` at the project root and set where each of
the above is. `mods` can be left out: the app is then built without HD UI. So can `prostreet`: then without the ProStreet handling. Relative paths are relative to the file itself. `toolchain.yml` isn't
committed. A toolchain file kept elsewhere is passed with `--toolchains <file>`.

## 5. version.yml

The app's version is in `version.yml` at the project root:

```yaml
version: 0.1.2
```

It must be one to three numbers separated by dots, with `-1`, `-2` ... after them for a test build (`0.1.3-1`). `--version` overrides it for one build.

## 6. Build

```powershell
python tools/build_ipa.py
```

Or, with a toolchain file elsewhere and another version:

```powershell
python tools/build_ipa.py --toolchains D:/Undercover/toolchain.yml --version 0.1.2
```

The IPA is `builds/Undercover-<version>.ipa`. The first build takes a while: it builds
XenonRecomp, recompiles the game and compiles about 700 files of generated code. After
that, a step only runs again when what it reads has changed. Build output is in `out/`;
deleting it starts over.

The steps, in order:

1. XenonRecomp: applies `recomp/xenonrecomp.patch` to the clone, builds it
2. `out/xexdump.exe` and `out/xexpatch.exe` (from `tools/xexdump/`)
3. `tools/tu3.py`: the game's program, with Title Update 3 applied, to `out/private/tu3`
4. `tools/recomp.py`: the program recompiled to C++, in `out/recomp/ppc`
5. `tools/build_guest.py`: that code compiled for arm64
6. `tools/build_ffmpeg.py`: FFmpeg's XMA decoder (with a few changes, listed in that file), and its MP3 decoder for the mods' sounds
7. `tools/gen_hdui.py`: HD UI's packs, to `out/mods/app` (when `mods` is set)
8. `tools/gen_prostreet.py`: ProStreet's car physics and the values of its cars and cameras, to `out/prostreet` (when `prostreet` is set)
9. The app, linked and packed into the IPA

The other mods need nothing here. The overhauls are never in the IPA: the app makes them on the phone from the player's
own downloads (`src/modbuild`). MW Physics and Music in Free Roam are code of the app.

The app builds the game's shaders before its first start, from a list (`assets/pipelines.txt`). What
a phone met beyond that list is in `cache/pipelines.bin`, in the app's folder in the Files app. Put that
file at the project root and the next build adds it to the list and the IPA. The file has shaders of
the game in it, so git ignores it; the list has none.

## 7. Install

The IPA is unsigned. Sign and install it with your sideloading tool of choice. Then put the
disc image (and DLC, if you have any) in the app's folder in the Files app: see the
[README](../README.md).
