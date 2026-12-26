# Splatoon Raiders

The profile is in `games/splatoon-raiders`. Build and install
the game like the others: [usage.md](usage.md). You need your own dump.

The patches are made for version 1.1.0 of the game: update version `65536`,
`main` module id `663c2e087a083f05307f229dfc4042d5`.

It was tested as a title of the runtime only, with the game's files on the SD
card (`pack-game.py pack games/splatoon-raiders --runtime-only`). A title that
holds the game's files is not tested.

## What it was tested on

One console: a Switch OLED (Mariko) with 4 GB of RAM, firmware 23.0.1,
Atmosphere 1.12.2, overclocked:

| | CPU | GPU | RAM |
|---|---|---|---|
| charging | 2295 MHz | 1267 MHz | 2133 MHz |
| battery | 1963 MHz | 1267 MHz | 2133 MHz |

These clocks are past the console's own limits. They cost battery and heat,
not every console runs them, and you use them at your own risk. Stock clocks
and the first Switch (Erista) are not tested.

The full settings, voltages included:
[splatoon-raiders-hardware.md](splatoon-raiders-hardware.md).

## How it runs there

- 30 frames per second in the camp and on most islands played, with single
  late frames (about 1 in 100). Loading a sublevel stops the picture for a few
  tenths of a second.
- 25 to 29 on the heaviest one so far, a large volcanic island. Both processors
  are busy there most of each frame, one after the other: a smaller picture
  alone does not bring it to 30, so the runtime keeps the larger one.
- The scene is drawn at 324 to 702 lines, whatever the GPU manages in time, and
  gathered over several frames to 1280x720. On the islands it is mostly 540 to
  702.
- Settings used: render resolution 1280x720, lowest resolution 576x324,
  upscaling "Bilinear + sharpening", frame limit 30. They are the profile's
  defaults, except the frame limit.

## Pictures

Taken on that console with 0.1.7.1-splatoon.3, on a test user with cheats on
(infinite health, one-hit kills, experience x10), so that is why the numbers on
the enemies are so large.

| | |
|---|---|
| ![The camp](images/splatoon-raiders/camp.jpg) | ![A swamp island](images/splatoon-raiders/swamp.jpg) |
| ![Ink on the ground and on a wall](images/splatoon-raiders/ink.jpg) | ![Buried ruins, a fight over lava](images/splatoon-raiders/ruins.jpg) |

[One minute of video](https://github.com/bl3ff0/Ounce2NX/releases/download/v0.1.7.1-splatoon.3/splatoon-raiders-gameplay.mp4):
four pieces recorded by the console itself (1280x720, 30 frames per second),
joined, without sound.

## Known problems

- Large islands with many enemies can fall below 30 frames per second (above).
- With ink effects over the whole screen the scene drops to about 380 to 410
  lines for some seconds, and the picture is soft.
- In long sessions the console could run out of memory: black sky or a heavy
  stutter. It happened once after about 40 minutes with 0.1.7.1-splatoon.1, and
  once after 47 minutes with splatoon.2 (8 frames per second in the equipment
  menu). Since splatoon.3 more unused memory goes to the SD card and more is kept
  free. In two test runs of about 20 and 9 minutes, with the equipment menu, the
  map and seven short trips to islands, it did not happen and at least 150 MiB stayed
  free. **A session as long as those two has not been repeated yet.** If it
  happens, close the game and start it again.
- Some coloured squares on the floor of one island (Rovine sepolte Pepecacio,
  sublevel 1, in the Italian game).
- With `video_capture` on, one sound stayed silent in one place (seen once).
- Not tested: online play, the whole story, docked mode.

## Experimental: 60 frames per second with frame generation

Off by default and not finished. It is here for anyone who wants to go on with
it; this fork does not plan to.

The runtime's frame generation (made for Donkey Kong Bananza) also runs in this
game: 30 frames per second drawn by the game, and one made between each two.

What was seen, in one session of about eight minutes on the console above, with
the `performance` network. Only the camp was looked at closely:

- The console showed a steady 60 pictures per second in the camp, at 1267 MHz
  for the GPU, without a crash.
- **The picture is very blurry in motion**, most of all around the player's
  figure. That is why it stays off.
- The controls do not get faster: the game itself still runs at 30, and each
  picture is shown one refresh later (16.7 ms).
- Not tested: the `quality` network, other values of `frame_generation_flow`,
  stock clocks, long sessions.

To try it:

1. Make `limitlessnx-network.pack` from the `Lossless.dll` of your own copy of
   Lossless Scaling, and put it on the SD card:
   [usage.md](usage.md#frame-generation). The file is in no download here. Do
   not share it.
2. In the Ounce2NX app on the console, open the game, then **Graphics**,
   **Frame generation**, `performance`. The release 0.1.7.1-splatoon.3 does not
   show this choice for this game yet: with it, add these lines at the end of
   `/switch/ounce2nx/games/splatoon-raiders/game.ini` instead (this is how it
   was tested):

   ```ini
   frame_generation = performance
   frame_generation_target = 60
   frame_generation_delay = on
   ```

3. With the file on the SD card, Donkey Kong Bananza turns its frame generation
   on too, if you have it. Turn it off in that game's settings if you do not
   want it.

Where to go on: the profile has no `frame_generation_ui_shader` for this game,
so the HUD is part of the made pictures (`games/bananza/profile.ini` shows how
it is done there), and `frame_generation_flow` was left at its default (a flow
of 320x180 in the log).

## What the profile does

- **Memory.** The game expects far more than a Switch 1 has. What it has loaded
  but does not use is kept compressed until something uses it, part of the
  compressed data goes to a 768 MiB file on the SD card, and the sound pool
  lies in memory the console keeps for its menus.
- **Resolution.** The runtime decides the scene's size from the GPU's time, in
  steps, in place of the game's controller.
- **Ink.** Large zones have ink maps of a lower density. The game's checks of
  what a character stands in are adapted to it.
- **Pictures.** Interface pictures made for 3840x2160 are averaged when they
  are drawn smaller. A few very large render targets are 1280x720.
