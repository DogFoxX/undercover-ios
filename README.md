<p align="center">
  <img src="assets/hero.png" alt="Undercover for iOS" width="640">
</p>

<h3 align="center">NFS Undercover Xbox 360 recompiled to run natively on iOS</h3>

<div align="center">

[![Static Badge](https://img.shields.io/badge/Listed_on-PortLibrary-black?labelColor=%23c8f76a)](https://portlibrary.com/port/nfs-undercover-ios/)
[![Static Badge](https://img.shields.io/badge/Listed_on-PlayPorted-black?labelColor=%23d0275a)](https://playported.com/ports/4328-need-for-speed-undercover/)

</div>

> [!NOTE]
> This project was built with the help of [Claude Code](https://claude.com/claude-code).

> [!IMPORTANT]
> **Bring your own files.** This project does not redistribute any game files: no ISO, no title
> updates and no DLC. You provide them yourself, from your own copy of the game.

> [!WARNING]
> Early days: the first goal is to get the game running. Best with a controller; it can be played by touch as well.

## About

This project uses [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) to recompile the
game's Xbox 360 code into C++, ahead of time. Everything that runs that code on iOS is the
project's own custom runtime, shared with
[ProStreet for iOS](https://github.com/DogFoxX/prostreet-ios): the stand-in for the console's
operating system, the Metal renderer for its graphics chip, the audio, and the iOS app around it.
[docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md) explains how it fits together.

## Running the game

You need an iPhone or iPad on iOS 18 or newer, and your own US Xbox 360 copy of
Need for Speed Undercover as an `.iso`, with Title Update 3.

1. **Sideload the IPA.** It is unsigned: install it with the signing app of your choice.
2. **Create a profile.** Open the app and tap **New Profile** on the home screen.
3. **Add the game files**, in the Files app (**On My iPhone → Undercover**: the `.iso`, `TU3.zip`,
   and DLC in a `DLC` folder) or from **Settings → System** in the launcher.

   The ISO must be the US disc (Title ID `45410876`, Media ID `37D3322A`). Title Update 3 is
   required. Three DLC packs are supported: Challenge Series Expansion, Boss Car Bundle and
   Collector's Edition Upgrade.

4. **Play.**

## Mods

The app supports these mods, all in **Settings → Game** and all off at first. What you turn on or off there is used from
the next Play. Many of an overhaul's options can also be changed while you play, in the in-game menu under **Game**.

### Overhauls

Overhauls aren't in the app. Download them from their pages, and the app makes them fit this version of the game, on your
device. They were made for the PC game; none of their programs are run.

| Mod                                                                                        | What it changes                                                                | File                       | Free space to install | Kept         |
| ------------------------------------------------------------------------------------------ | ------------------------------------------------------------------------------ | -------------------------- | --------------------- | ------------ |
| [Director's Cut](https://nfsmods.xyz/mod/7696), by 5PKDrive                                | Lighting, handling, camera, police, rivals                                     | `nfsucdirectorscutmod.zip` | about 50 MB           | under 1 MB   |
| [Project Reformed](https://nfsmods.xyz/mod/1998), by LegSolo and the Reformed team         | New cars, engine sounds, handling, lighting, skies, HUD, races, rivals         | `Project R 8.0 (v1.2).rar` | about 750 MB          | about 310 MB |
| [Undercover Exposed](https://nfsmods.xyz/mod/4014), by needeka, dark55588 and the UCE Team | New cars, rivals, handling, nights with car lights, HUD, police, race barriers | `UCE 1.4.4.7z`             | about 1.2 GB          | about 1 GB   |

1. Load the game's ISO in the app first: an overhaul is made from the download and your copy of the game.
2. Put the files, as they are, in **On My iPhone → Undercover → mods** in the Files app. Or let the app look in a folder of
   yours (a `mods` folder in Downloads, say), or pick a file, whatever its name.
3. The app installs what it finds. Turn one on in **Settings → Game**: you can have all of them installed, but only one on
   at a time. Its parts and choices are under **Extra Options**.

`RetexturedTriCity.rar` is optional and adds its city textures to Project Reformed; installing it takes about 1.8 GB of
free space for a while. Undercover Exposed's Challenge Series needs the Challenge Series Expansion DLC. The overhauls'
textures need an A17 Pro chip or newer.

Not everything of the PC mods is there: what their PC plugins do is only in where it was made again for this version.

### In the app

- **MW Physics**, by gaycoderprincess: your car drives as in Need for Speed Most Wanted (2005), and rivals and the police
  too if you like. It takes the place of an overhaul's handling. Cars it has no data for keep the game's own.
- **ProStreet handling**: your car, rivals and the police drive as in Need for Speed ProStreet. With its
  slipstream, its cameras, its ABS, stability and traction control, and with Noob's Handling by NoobSolid26, Sharp Driving by Silver Racer, the Steering Input Fix by Jammygamer and the Centered Hood Cam by ArdaCsknn as options. For the game's own and the DLC's cars, not together with an overhaul. Only in an app that was built with your own copy of ProStreet.
- **HD UI**, by Gxbbykko: sharper menus, HUD, icons and fonts, with Xbox or PlayStation button icons. Needs an A17 Pro chip
  or newer. Together with an overhaul, some of the pictures don't fit in the game's memory and stay the game's own.
- **Music in Free Roam**: the races' songs while you drive around, with a card that names most of them.

## Playing without a controller

- **Driving**: buttons on the screen, with steering by buttons or like a stick. **Settings → Controls** has their opacity,
  and **Edit Positions** moves and sizes them. Gyro steering is there too, also with a controller.
- **Menus, map and garage**: touch the game itself. Lists scroll, the first tap on an entry marks it and the second opens
  it; the map is dragged and pinched; a vinyl or a colour follows your finger, and two fingers turn the camera.
- **Photo Mode**: drag to turn the camera, pinch to zoom. The camera button saves the picture to Photos.

## Building your own IPA

The IPA is built on Windows, without a Mac, from your own copy of the game (and of HD UI, if you want it in): see
[docs/BUILD.md](docs/BUILD.md).

## Credits

Thanks to [XenonRecomp](https://github.com/hedge-dev/XenonRecomp), which recompiles the game's
code, and to [FFmpeg](https://ffmpeg.org/), whose decoders play its audio and the mods'.

MW Physics is [UndercoverMWPhysics](https://github.com/gaycoderprincess/UndercoverMWPhysics) by gaycoderprincess
([its page](https://nfsmods.xyz/mod/7339)), built on Brawltendo's and dbalatoni13's work. Its code here, changed for this
port, is under the Mozilla Public License 2.0: see [src/runtime/mw](src/runtime/mw/README.md).

The ProStreet handling's Noob's Handling is [NoobSolid26's Handling Overhaul](https://nfsmods.xyz/mod/6557), its Sharp Driving
[Silver Racer's](https://nfsmods.xyz/mod/2175), its Steering Input Fix [Jammygamer's](https://nfsmods.xyz/mod/7420), its Centered Hood Cam
[ArdaCsknn's](https://nfsmods.xyz/mod/1127).

HD UI is the [Undercover HD User Interface Package](https://github.com/Gxbbykko/Undercover-HD-User-Interface-Package) by
Gxbbykko. Project Reformed's city textures are from Retextured Tri-City.

## License

GPLv3: see [LICENSE](LICENSE). Need for Speed Undercover is a trademark of Electronic Arts. This
project is not affiliated with or endorsed by Electronic Arts.
