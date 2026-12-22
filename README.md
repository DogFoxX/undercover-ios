<p align="center">
  <img src="assets/hero.png" alt="Undercover for iOS" width="640">
</p>

<h3 align="center">NFS Undercover Xbox 360 recompiled to run natively on iOS</h3>

> [!NOTE]
> This project was built with the help of [Claude Code](https://claude.com/claude-code).

> [!IMPORTANT]
> **Bring your own files.** This project does not redistribute any game files: no ISO, no title
> updates and no DLC. You provide them yourself, from your own copy of the game.

> [!WARNING]
> Early days: the first goal is to get the game running. A controller is needed.

## About

This project uses [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) to recompile the
game's Xbox 360 code into C++, ahead of time. Everything that runs that code on iOS is the
project's own custom runtime, shared with
[ProStreet for iOS](https://github.com/DogFoxX/prostreet-ios): the stand-in for the console's
operating system, the Metal renderer for its graphics chip, the audio, and the iOS app around it.
[docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md) explains how it fits together.

## Running the game

You need an iPhone or iPad on iOS 18 or newer, a controller, and your own US Xbox 360 copy of
Need for Speed Undercover as an `.iso`, with Title Update 3.

1. **Sideload the IPA.** It is unsigned: install it with the signing app of your choice.
2. **Create a profile.** Open the app and tap **New Profile** on the home screen.
3. **Add the game files**, in the Files app (**On My iPhone → Undercover**: the `.iso`, `TU3.zip`,
   and DLC in a `DLC` folder) or from **Settings → System** in the launcher.

   The ISO must be the US disc (Title ID `45410876`, Media ID `37D3322A`). Title Update 3 is
   required. Three DLC packs are supported: Challenge Series Expansion, Boss Car Bundle and
   Collector's Edition Upgrade.
4. **Play.**

## Building your own IPA

The IPA is built on Windows, without a Mac, from your own copy of the game: see
[docs/BUILD.md](docs/BUILD.md).

## Credits

Thanks to [XenonRecomp](https://github.com/hedge-dev/XenonRecomp), which recompiles the game's
code, and to [FFmpeg](https://ffmpeg.org/), whose XMA decoder plays its audio.

## License

GPLv3: see [LICENSE](LICENSE). Need for Speed Undercover is a trademark of Electronic Arts. This
project is not affiliated with or endorsed by Electronic Arts.
