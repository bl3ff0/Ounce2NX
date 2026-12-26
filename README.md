<p align="center">
  <img src="docs/images/splatoon-raiders/banner.svg" alt="Ounce2NX: Splatoon Raiders on a Switch 1" width="100%">
</p>

<p align="center">
  <a href="https://github.com/bl3ff0/Ounce2NX/releases/latest"><img src="https://img.shields.io/github/v/release/bl3ff0/Ounce2NX?label=release&color=8b3dff" alt="Latest release"></a>
  <a href="https://github.com/bl3ff0/Ounce2NX/releases"><img src="https://img.shields.io/github/downloads/bl3ff0/Ounce2NX/total?color=8b3dff" alt="Downloads"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-8b3dff" alt="MIT license"></a>
  <a href="https://github.com/traumzip/Ounce2NX"><img src="https://img.shields.io/badge/fork%20of-traumzip%2FOunce2NX-444" alt="Fork of traumzip/Ounce2NX"></a>
</p>

<p align="center">
  <b><a href="https://github.com/bl3ff0/Ounce2NX/releases/latest">Download</a></b> ·
  <a href="https://github.com/bl3ff0/Ounce2NX/releases/download/v0.1.7.1-splatoon.3/splatoon-raiders-gameplay.mp4">Video</a> ·
  <a href="docs/splatoon-raiders.md">How it runs</a> ·
  <a href="docs/splatoon-raiders-hardware.md">Hardware and overclock</a> ·
  <a href="#getting-started">Getting started</a> ·
  <a href="#credits">Credits</a>
</p>

Ounce2NX runs Switch 2 games natively on a Switch 1, from your own game
dumps. Each game gets its own installable NSP. The game's code runs directly on
the Switch 1; Ounce2NX fills in what the Switch 1 is missing and converts the
game's shaders for its GPU.

> [!NOTE]
> **This is an unofficial fork** of
> [traumzip/Ounce2NX](https://github.com/traumzip/Ounce2NX), based on its
> version 0.1.7.1. It adds **Splatoon Raiders** and what the runtime needed for
> it. For the other games, use the original project. Report problems with
> Splatoon Raiders [here](https://github.com/bl3ff0/Ounce2NX/issues), not there.

## Splatoon Raiders

| | |
|:---:|:---:|
| ![The camp](docs/images/splatoon-raiders/camp.jpg) | ![A swamp island](docs/images/splatoon-raiders/swamp.jpg) |
| The camp | A swamp island |
| ![Ink on the ground and on a wall](docs/images/splatoon-raiders/ink.jpg) | ![Buried ruins, a fight over lava](docs/images/splatoon-raiders/ruins.jpg) |
| Ink on walls and ground | Buried ruins |

*Taken on the console, with cheats on: that is why the numbers are so large.*

| | |
|---|---|
| **Frame rate** | 30 in the camp and on most islands, 25 to 29 on the heaviest one; 22 to 28 for a while when a mission loads |
| **Picture** | 1280x720, the scene drawn at 324 to 702 lines and gathered over several frames |
| **Game version** | 1.1.0, from your own dump |
| **Tested on** | one Switch OLED with 4 GB of RAM, [overclocked](docs/splatoon-raiders-hardware.md) |
| **Not tested** | stock clocks, the first Switch (Erista), docked mode, online play, the whole story |

> [!IMPORTANT]
> These results need overclocking: CPU 2295 MHz, GPU 1267 MHz, RAM 2133 MHz.
> The exact settings and the risks are in
> [Hardware and overclock](docs/splatoon-raiders-hardware.md). Long sessions
> can still run out of memory: see the
> [known problems](docs/splatoon-raiders.md#known-problems).

## Games (work in progress)

- Pokopia
- Mario Tennis Fever
- Fast Fusion
- Donkey Kong Bananza (experimental)
- Mewgenics
- **Splatoon Raiders** (needs overclocking; only in this fork)

To hide experimental games in the desktop app, turn off **Settings** >
**Show experimental games**.

## What you need

- A Switch 1 on firmware 23.5.0 or newer, with Atmosphère and signature
  patches
- Your own dump of the game: its `exefs` and `romfs` folders, or a `.nup`
  file
- Optional: your own dumps of the game's DLC
- Your console's keys (`prod.keys`)
- A PC with Linux or Windows 10/11, or a Mac with Apple silicon
- An FTP app on the Switch or a card reader, to copy the Ounce2NX app to the
  console the first time
- Optional: a USB cable, for installs and copies
- Optional: `Lossless.dll` from your own copy of Lossless Scaling 3.2.2 or
  3.3, for frame generation in Donkey Kong Bananza

## Getting started

1. Download the desktop app from [Releases](../../releases) and start it:

   | System | File |
   |---|---|
   | Linux | `Ounce2NX-x86_64.AppImage` |
   | Windows 10 and 11 | `Ounce2NX-windows-x86_64.zip` |
   | macOS | no app in this fork; [build the title with Docker](docs/building.md#with-docker-only-also-on-a-mac) |

   Windows and macOS warn before the first start:
   [what to click](docs/gui.md#start-the-app).
2. In **Setup**, choose your console keys.
3. In **Console**, choose how to reach the console and test it. Then press
   **Copy** beside **Settings app**. It puts the **Ounce2NX** app on the console.
   By hand: put `Ounce2NX.nro` from [Releases](../../releases) into
   `/switch/ounce2nx/` on the SD card.
4. In **Games**, open your game and follow its steps.
5. For the last step, open **Ounce2NX** in the console's homebrew menu, then
   **System**, **Install a title**. The desktop app installs the title over USB
   or the network. Then start the game from the home screen.

To change a game's settings, open the **Ounce2NX** app in the homebrew menu,
or press + or − on the game's start screen.

### Other NSP installers

Awoo, DBI and other installers can install the title too. The full title's
`.nsp` is all they need.

- If an older version is installed, remove it with **Delete Software** first.
  Other installers can leave its data behind, and you lose that space. Your
  saves stay. **Install a title** in the **Ounce2NX** app removes the old
  version itself.
- An `Update.nsp` only works on top of the full title it was made from.

More in [docs/gui.md](docs/gui.md#the-nsp-file).

## Building from source

With devkitPro installed:

```bash
./scripts/bootstrap.sh
source scripts/env.sh
make shader-tools
make gui
```

Details in [docs/building.md](docs/building.md). The command line tools are
in [docs/usage.md](docs/usage.md).

## Documentation

- [docs/gui.md](docs/gui.md): the desktop app
- [docs/usage.md](docs/usage.md): the command line tools
- [docs/building.md](docs/building.md): building from source
- [docs/profile.md](docs/profile.md): game profiles
- [docs/faq.md](docs/faq.md): questions and answers
- [docs/splatoon-raiders.md](docs/splatoon-raiders.md): Splatoon Raiders
- [docs/splatoon-raiders-hardware.md](docs/splatoon-raiders-hardware.md): test
  hardware and overclock
- [docs/licences.md](docs/licences.md): third-party licences

## Legal

Only use dumps of games you own, on a console you own.

Ounce2NX contains no game files, keys or Nintendo code. Your keys stay on
your PC and are only used to pack the title. What you build from your dump
(titles, shader packs, movie packs) contains game data, so don't share it.
The same goes for the frame generation file made from your `Lossless.dll`:
Ounce2NX contains nothing from Lossless Scaling.

Questions about getting games, keys or dumps will be closed.

Ounce2NX is not affiliated with Nintendo or Lossless Scaling. Nintendo
Switch is a trademark of Nintendo. Game names belong to their owners.

## Credits

### Ounce2NX

- [**traumzip**](https://github.com/traumzip/Ounce2NX): the author of Ounce2NX.
  The runtime, the apps, the tools and the other games' profiles are theirs; this
  fork stands on that work
- [P4rfa1t](https://github.com/P4rfa1t/Ounce2NX), Arthur Freitas and dzkkt:
  contributions to Ounce2NX that this fork carries too

### This fork

- [bl3ff0](https://github.com/bl3ff0): the fork, the console, the tests and the
  gameplay
- Claude (Anthropic): wrote the Splatoon Raiders profile, the changes to the
  runtime and these pages, together with bl3ff0

### Used for the tests and the cheats

- [O2N-Cheats](https://github.com/P4rfa1t/O2N-Cheats) by P4rfa1t: the overlay
  the optional cheat file is made for
- [Horizon OC](https://github.com/Horizon-OC/Horizon-OC) by Souldbminer,
  Lightos_ and its contributors: the overclock
- [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere) and
  [hekate](https://github.com/CTCaer/hekate) by CTCaer: what the console runs on
- [Ultrahand Overlay](https://github.com/ppkantorski/Ultrahand-Overlay) by
  ppkantorski,
  [Status Monitor](https://github.com/masagrator/Status-Monitor-Overlay) and
  [SaltyNX](https://github.com/masagrator/SaltyNX) by masagrator: overlays and
  the frame rate on screen
- [SysDVR](https://github.com/exelix11/SysDVR) by exelix11 and
  [sys-autopilot](https://github.com/TooTallNate/sys-autopilot) by TooTallNate:
  screen, remote control and logs during the tests
- [DBI](https://github.com/rashevskyv/dbi): installing titles

### What Ounce2NX is built with

- limitlessNX contributors: the frame generation library
- [devkitPro](https://devkitpro.org/), [libnx](https://github.com/switchbrew/libnx),
  deko3d and uam: toolchain, system library and graphics
- [nxnative](https://github.com/seedds/nxnative): the video decoder
  protocol, the Switch 2 shader decoder, the shader extractor's design and
  the CRA archive reader
- Ryujinx's shader library: shader translation
- [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere): kernel
  reference
- [nx-hbloader](https://github.com/switchbrew/nx-hbloader): how game code is
  loaded
- [libvpx](https://chromium.googlesource.com/webm/libvpx): movie decoding
- [AMD FidelityFX Super Resolution 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR):
  upscaling
- Timothy Lottes' FXAA 3.11: the anti-aliasing algorithm
- [borealis](https://github.com/xfangfang/borealis): the settings app and
  desktop app UI
- [hacBrewPack](https://github.com/gayhearts/hacBrewPack) and
  [Mbed TLS](https://github.com/Mbed-TLS/mbedtls): NSP packing
- [FFmpeg](https://ffmpeg.org) and
  [astc-encoder](https://github.com/ARM-software/astc-encoder): movie and
  picture conversion
- [libusb](https://libusb.info) and
  [mimalloc](https://github.com/microsoft/mimalloc): USB installs and faster
  shader builds
- [IBM Plex](https://github.com/IBM/plex), [stb](https://github.com/nothings/stb),
  [SDL2](https://libsdl.org),
  [python-build-standalone](https://github.com/astral-sh/python-build-standalone),
  the [AppImage runtime](https://github.com/AppImage/type2-runtime) and the
  .NET runtime

Licence texts: [docs/licences.md](docs/licences.md).

## License

MIT, see [LICENSE](LICENSE).
