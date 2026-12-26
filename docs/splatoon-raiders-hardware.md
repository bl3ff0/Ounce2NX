# Splatoon Raiders: test hardware and overclock

Everything in [splatoon-raiders.md](splatoon-raiders.md) was measured on one
console with these settings. They were read from the console on 26 December 2026,
not written from memory.

> [!WARNING]
> These clocks are past the console's own limits and some voltages are changed.
> You use them at your own risk. RAM that is not stable can corrupt the SD card
> and the emuMMC: make a backup first. **Do not copy the voltages blindly**: no
> two chips are the same. Go up in steps and test each one.

## Console

| | |
|---|---|
| Model | Switch OLED, SoC Tegra X1+ (Mariko), 4 GB of RAM |
| Screen | handheld, 1280x720; docked mode was not tested |
| Firmware | 23.0.1, on an emuMMC |
| Custom firmware | Atmosphere 1.12.2, started from hekate |
| Overclock tool | [Horizon OC](https://github.com/Horizon-OC/Horizon-OC) 2.6.1 |
| Game | Splatoon Raiders 1.1.0, title of the runtime only, files on the SD card |
| Power while measuring | plugged in |
| Fan | fixed at 100% in the last tests (about 41 °C on the SoC in the camp). With an automatic profile the owner saw more than 60 °C in long sessions |

The model of the SD card, the maker of the RAM chips and the quality of the SoC
(speedo) were not noted. All three can change what your console manages.

## Clocks used for the game

| | CPU | GPU | RAM |
|---|---|---|---|
| Charging (measured) | 2295 MHz | 1267 MHz | 2133 MHz |
| On battery (set, not measured on its own) | 1963 MHz | 1267 MHz | 2133 MHz |

In the logs of the test runs the console stayed at 2295 / 1267 / 2133 in every
one of the measured windows (about 20 seconds each).

### The game's profile in Horizon OC

Section of `/config/horizon-oc/config.ini`. In the menu the GPU step is called
1268. Governor `257` means off for both CPU and GPU, so the clocks do not go down
between frames.

```ini
[0100F03ADB3FC000]
handheld_cpu=1963
handheld_gpu=1268
handheld_mem=2133
handheld_governor=257
handheld_charging_usb_cpu=2295
handheld_charging_usb_gpu=1268
handheld_charging_usb_mem=2133
handheld_charging_usb_governor=257
handheld_charging_official_cpu=2295
handheld_charging_official_gpu=1268
handheld_charging_official_mem=2133
handheld_charging_official_governor=257
```

`uncapped_clocks=1` is on as well. It switches off Horizon OC's own safety caps
for the GPU, on battery too, where this draws more from the battery than those
caps allow. If you play on battery, think about leaving it off and accept a
lower resolution.

## Settings of the overclock itself

What Horizon OC writes into its KIP. They count from the next boot.

| Setting | Value |
|---|---|
| RAM max clock | 2133 MHz |
| RAM voltage (VDD2 / VDDQ) | 1175 mV / 600 mV |
| RAM timings | all at their default (0) |
| Step mode | 2 |
| CPU max clock | 2397 MHz (the game uses 2295) |
| CPU boost clock | 1963 MHz |
| CPU max voltage | 1120 mV |
| CPU undervolt, high clocks | 1 |
| CPU undervolt, low clocks | 0 |
| CPU undervolt table | 1683 MHz Tbreak |
| CPU lowest voltage, low / high clocks | 620 mV / 750 mV |
| GPU undervolt table | HiOPT - 15 mV |
| GPU lowest / highest voltage | 610 mV / 850 mV |

Without the CPU undervolt for high clocks set to 1 or more, the CPU stayed at
1963 MHz whatever the profile asked for.

## Settings of the game

In the Ounce2NX app, or `settings.ini` in the game's folder:

```ini
render = 1280x720
upscaling = sharp
dynamic = on
dynamic_floor = 576x324
texture_size = 256
ram_compression = on
fourth_core = on
fps_limit = 30
video_capture = off
```

`video_capture = on` is needed for the console's own recordings and for SysDVR.
It takes 96 MiB of memory away from the game. With SysDVR running, one spot in
the camp was drawn at 522 lines, and at 540 to 558 without it.

## With less than this

Not tested in this version. The scene's size follows what the GPU manages, so
a slower GPU should first cost resolution and then frames; a slower CPU costs
frames on the large islands. Reports from other consoles are welcome in the
[issues](https://github.com/bl3ff0/Ounce2NX/issues): write the model, the clocks,
the island and the frame rate.
