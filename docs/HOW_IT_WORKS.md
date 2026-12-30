# How it works

Undercover for iOS runs the Xbox 360 version of Need for Speed Undercover natively on an
iPhone or iPad. It is not an emulator that interprets the console's code as it runs: the
game's own program is translated ahead of time into C++, compiled for the phone's ARM CPU,
and linked with a runtime that stands in for the Xbox 360's operating system, graphics
chip and sound hardware.

This page explains how, from the disc image to a running game.

## What the repo has, and what it doesn't

The repo holds no part of the game. To build the app you need your own copy of it:
the US disc image (`.iso`) and Title Update 3. The build reads the game's program from them
and recompiles it on your machine. At launch the app reads everything else, the cars,
tracks, sounds and videos, from the same disc image, which you put on the phone.

What the repo does have:

| Folder | What |
| --- | --- |
| `src/runtime/` | The stand-in for the console: memory, the kernel and system library functions, threads, files, the GPU's command processor, audio, saves and DLC; also the cheats and what the mods change in the game |
| `src/gpu/` | The graphics: the console GPU's shaders, textures and render targets, done with Metal |
| `src/app/` | The iOS app: the launcher, the game's screen, controllers, touch, gyro and audio output |
| `src/modbuild/` | The mods: makes the PC mods' downloads into files for the Xbox 360 version, on the phone |
| `src/core/` | Plain C++ the app uses: reading disc images, packages, zips, profiles and saves |
| `recomp/` | The recompiler's settings for this game, and our changes to the recompiler |
| `tools/` | The build: the scripts that go from the disc to the IPA |
| `assets/` | The app's icon and images |

## From the disc to the IPA

`tools/build_ipa.py` runs every step (see [BUILD.md](BUILD.md)):

1. **The game's program.** The Xbox 360 runs `default.xex`, an encrypted and compressed
   PowerPC program on the disc. `tools/tu3.py` takes it out of the disc image and applies
   Title Update 3's patch to it, so the app runs the game as last updated.
2. **Recompiling it.** [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) turns each
   of the program's PowerPC routines into a C++ function (`tools/recomp.py`, about 700 files
   of generated code). This is called *static recompilation*: it happens once, at build
   time, rather than while the game runs.
3. **Compiling it for the phone.** That C++ is compiled with LLVM for arm64
   (`tools/build_guest.py`), along with a small part of FFmpeg that decodes the console's
   XMA audio and the mods' MP3s (`tools/build_ffmpeg.py`).
4. **The app.** The runtime, the renderer and the iOS app are compiled and linked with
   them, and it is all packed into an unsigned IPA.

All of this runs on Windows with LLVM and the iPhoneOS SDK, without a Mac.

## Static recompilation

The console's CPU is a 3-core PowerPC (Xenon). Each instruction of the game becomes a
line of C++ that does the same thing on a structure that holds the CPU's registers.
For example, `add r3, r4, r5` becomes `ctx.r3.u64 = ctx.r4.u64 + ctx.r5.u64;`. The C++
compiler then optimises those functions like any other code, so they run at native speed.

Some things the recompiler can't see on its own, so `recomp/` gives them to it:

- **Where routines start and end.** A routine that is only reached through a pointer, or
  that has no entry in the program's exception tables, has to be listed. `tools/recomp.py`
  finds the pointers to code and recompiles until no new ones turn up, and it fails the
  build if a routine looks cut short.
- **Switch statements.** Their jump tables are found by XenonRecomp's analyser and by
  `tools/find_inline_switches.py`, plus a few listed by hand.
- **Instructions XenonRecomp didn't support yet, and jump tables in its analysis.**
  These are our changes to it, in `recomp/xenonrecomp.patch`, applied by the build. See
  [`recomp/NOTES.md`](../recomp/NOTES.md).
- **Memory ordering.** The console's CPU, like ARM's, may reorder memory accesses, and the
  game uses barrier instructions between its threads. The recompiler only leaves them as
  comments, so `tools/recomp.py` turns each one into a real fence. Where the game hands frames
  from its main thread to its render thread it has no barriers at all, since the Xbox CPU keeps
  stores in order; `tools/recomp.py` adds them there.

The console is big-endian and the iPhone little-endian, so every load and store of the
game's memory swaps bytes. The game sees its own 4 GiB address space: the runtime reserves
4 GiB of the phone's virtual memory and maps the game's addresses into it, so a game
pointer is an offset from one base address.

A recompiled function can be replaced: they are weak symbols, so a function of the same
name in `src/runtime/` takes its place and can call the original. Hooks inside a function
are listed in `recomp/undercover.toml`. That is how the game's busy-waits are made to
sleep, and its `memcpy` and `memset` run natively.

## The console, re-created

At launch the runtime loads `default.xex` from the disc image into the game's memory
(the code is already in the app, but the program's data comes from the disc), applies
Title Update 3, and calls the game's entry point. From then on the game runs its own
code and calls the console's system libraries for everything else. Those calls land in
the runtime, which does the same thing with iOS. This is the same approach as *high-level
emulation*:

- **Kernel** (`kernel.cpp`, `threads.cpp`, `objects.cpp`, `waits.cpp`): the game's threads
  are real threads, and its events, semaphores, timers and waits map onto the host's.
- **Files** (`files.cpp`, `packages.cpp`): the game's paths are resolved to the disc image
  (read in place, never unpacked), to Title Update 3's files, to DLC packages (read in place
  as well), or to the app's folders for saves.
- **XAM, the system library** (`xam.cpp`): the player's profile, controllers, saves and
  DLC. Each profile in the launcher appears to the game as its own Xbox profile.
- **Audio** (`audio.cpp`, `app/Audio.mm`): the game mixes its own sound, as on the
  console. The runtime decodes its XMA streams with FFmpeg and plays the mix through iOS's
  audio output. Seven of the mixer's heaviest routines are written natively (`guest_dsp.cpp`), with
  the same results to the bit. When the mixer is late, playing waits for it as long as there is
  sound in reserve, so a phone that slows down doesn't stutter at once.

## Graphics

The console's GPU (Xenos) is driven by command packets that the game's Direct3D library
writes into a ring buffer. The runtime's command processor (`src/runtime/gpu.cpp`) reads
that ring as the GPU would, and the Metal renderer (`src/gpu/metal/metal_renderer.mm`) draws
what it asks for:

- **Shaders.** The game's shaders are Xenos microcode. Each is decoded
  (`src/gpu/shader.cpp`) and translated to Metal Shading Language (`src/gpu/msl.cpp`) the
  first time it is used, then compiled by Metal and kept. That takes long enough to be seen, so
  the app has a list of what the game uses (`assets/pipelines.txt`) and builds it all before the
  game's first start. Vertex shaders read vertex data
  straight from the game's memory, so nothing is copied. The console's GPU makes zero times anything
  zero, also zero times infinity; the translated shaders do the same where it can matter.
- **Textures.** The console stores textures tiled and big-endian, in formats of its own.
  They are untiled and converted for Metal (`src/gpu/texture.cpp`) and kept. The pages
  they are in are made read-only, so the renderer only looks at a texture again once the
  game has written to its memory (`src/runtime/watch.cpp`).
- **EDRAM and resolves.** The console draws into 10 MiB of fast on-chip memory (EDRAM) and
  then copies ("resolves") the result to a texture. The renderer keeps render targets as
  Metal textures and does the resolves as copies, or hands a texture over when a copy isn't
  needed (`src/gpu/edram_targets.h`). Because EDRAM is small, the game draws its 3D view
  in strips there; here it is drawn in one go (`src/runtime/tiling.cpp`).
- **Shadows.** The game draws three shadow maps and copies them side by side into one texture. Once
  two frames did that the same way, they are drawn straight into their places, and the world's geometry that
  lies outside a map is left out (`src/gpu/shadow_cull.h`). The shadows stay the same, for less work and heat.
- **On top of the console's picture:** a higher resolution, anti-aliasing, MetalFX upscaling, and
  frame rates other than 30 fps.
  These are settings in the launcher and in the in-game menu.

## The app

- **The launcher** (`src/app/Launcher.mm`) finds the disc image, Title Update 3 and the DLC
  in the app's folder (visible in the Files app), manages profiles and their saves, and holds
  the settings.
  Run from LiveContainer, it also has a button that goes back to it (`src/app/LiveContainer.mm`).
- **The game's screen** (`src/app/Game.mm`) runs the game, shows the in-game menu and the
  performance overlay, and passes on controllers (GameController).

## Cheats

`src/runtime/cheats.cpp` hooks the game's own routines (addresses in `recomp/NOTES.md`): each is changed only while
its cheat is on. The launcher reads the save's cash (`src/core/career.cpp`) but doesn't write saves:
Set Cash waits in its settings until the Career is driven.

## Mods

The overhauls are mods for the PC game. The app has none of their files: it takes the player's own downloads.

- **Installing** (`src/app/Mods.mm`, `src/modbuild/`). The app looks for the downloads, tells them apart by what is in them,
  and reads them as they are (zip, 7z, rar) without running anything. The PC and the Xbox 360 version keep the same data in
  different forms, so it is converted: values in the game's databases to tables of changes (`mods.dat`), pictures, cars,
  sounds and map sections to the console's formats, in packs. What the mod is compared with comes from the player's disc image.
  The disc image itself is never changed.
- **In the game** (`src/runtime/`). As the game reads a database, the changes are written into it before it is used
  (`mods.cpp`). Files that a mod replaces or adds are given in place of the disc's (`files.cpp`), pictures as the game makes its
  textures (`hd_textures.cpp`), which is also how HD UI works. What the mods' PC plugins do is code of this port:
  Undercover Exposed's car lights (`car_lights.cpp`), for one.
- **Real headlights and street lamps** (`src/gpu/night_lights.h`, `src/runtime/night_lights.cpp`; options of Undercover Exposed, off by default): the
  solid draws of the 3D view are drawn once more as each light sees them, into a depth map of its own. Before anything is laid over
  the picture, a pass takes each pixel's place from its depth and makes its colour brighter by the light that gets there.
- **While playing** (`mods_live.cpp`). An option changed in the in-game menu makes both versions of the databases, compares them,
  and writes the differences into the game's own records between two frames. What the game has worked out from them and keeps
  (cars, effects, paints, materials) it works out again (`mods_car.cpp`, `mods_effects.cpp`). What the game only reads as it starts, new
  cars for example, waits for the next Play; the menu leaves those options to the launcher.
- **Project Reformed's ReShade presets** are done again as passes over the finished frame (`src/gpu/looks.h`).
- **MW Physics** (`src/runtime/mw/`) is the PC plugin's own code, under its own licence. The game makes its engine, gearbox,
  suspension and tyres as always, then their tables of functions are swapped for the plugin's.
- **ProStreet handling** (`src/runtime/prostreet/`) is ProStreet's own code: `tools/gen_prostreet.py` takes 448 routines of the
  recompiled ProStreet (chassis, steering, tyres, engine), which then run beside Undercover's. ProStreet's objects are made in the
  game's memory, the tables of functions of the game's own are swapped for ones that lead there, and what ProStreet's code asks of
  its game (body, input, road, attributes) is answered from Undercover's. Its cameras are ProStreet's numbers in the game's own
  camera, which follows the car by ProStreet's routine then (still in the program, unused) and shakes by its formula. Rivals and police cars have it too: their drivers stay the game's own.
  Noob's Handling and Sharp Driving are other values for the same cars, worked out as the app is built (`Modded` in the tool)
  and picked as the game starts. Springs, shocks and ride height are Undercover's, whose streets are bumpier than ProStreet's
  tracks, and a car that tips over with wheels off the road gets a lower centre of gravity until it is back on them.
  The slipstream is ProStreet's too. The career's first car has the parts of ProStreet's first car and an engine package.
- **Touch driving controls** (`touch_drive.cpp`, `src/app/TouchDrive.mm`): the app draws the buttons and a speedometer
  and presses the controller's buttons for them. The game's HUD is told not to show its dial, and its minimap and the
  markers at the bottom are moved out of the way.
- **Touch in the menus** (`touch_menu.cpp`, `apt_screens.cpp`, `src/app/MenuTouch.mm`): the app only passes on where the
  fingers are. The game's menus are Flash-like movies; once a finger does something, the pieces on the screen and the
  scripts' variables are read, so what is touched is what the game shows. Mostly it ends as a controller's button; lists and pictures
  go by the menu's own step functions. The map, the camera around the car, a vinyl that is edited and the paint's colours
  are set to where the finger is, in the game's own values.
  In Photo Mode the app's own button saves the picture to Photos: the renderer draws the frame once more, without the
  buttons over it (`gpu::TakePicture`). The game's Snapshot only sends it to EA's server, which is closed.
- **Gyro steering** (`gyro.cpp`, `src/app/Gyro.mm`): added to the stick as the game reads it, with the
  game's own stick deadzone taken out of it. The driving camera can roll with the phone and look into corners.
- **Music in Free Roam** (`free_music.cpp`) asks the game's own music player for the races' songs.

## Not done yet

The app and runtime come from the [ProStreet port](https://github.com/DogFoxX/prostreet-ios). What
that one does with hooks in ProStreet's own routines has to be found again in Undercover: skipping the
Start screen, and 30 fps in the menus.
`src/runtime/unported.cpp` stands in for them, and the launcher doesn't show their settings.
