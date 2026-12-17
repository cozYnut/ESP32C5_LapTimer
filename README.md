# ESP32C5_LapTimer

An 8-channel 5.8 GHz FPV lap timer, scanner and spectrum analyzer that runs on a
single ESP32-C5 with a small LCD, and plugs into a laptop over USB.

Status: early development. Nothing here is tested on real hardware yet.

## Goals

- 8 pilots at once, timed by the C5's own 5 GHz radio (no RX5808 modules).
- FPVTrackside over one USB cable, in two modes:
  - **RotorHazard mode**: the board is a RotorHazard node; a RotorHazard server
    runs on the same laptop and FPVTrackside connects to it. This gives
    FPVTrackside's marshal screen.
  - **LapRF mode**: the board answers as an ImmersionRC LapRF 8-way, with no
    other software on the laptop.
- A screen that only displays: race (pilot cards), signal, spectrum, channels,
  settings and power meter. The BOOT button flips to the next screen; on the race screen a double press starts or stops a race.
- All setup from a browser page over USB, or from FPVTrackside.
- A spectrum view that names analog, DJI, HDZero and Wi-Fi signals.

## Hardware

[Waveshare ESP32-C5-LCD-1.47](https://docs.waveshare.com/ESP32-C5-LCD-1.47):
ESP32-C5 (4 MB flash, no PSRAM), 1.47" 172 x 320 ST7789 screen, BOOT and RESET
buttons, USB-Serial/JTAG.

## Setup guide

Step by step from a new board to timing laps: [docs/setup-guide.md](docs/setup-guide.md).

## Building

Needs ESP-IDF **v5.5.5** (the version the radio code is checked against, see
`docs/c5-radio-facts.md`).

ESP-IDF can't build a project whose path contains spaces. If your copy lives in
a folder like `Codes and apps/ESP32C5 lap timer`, copy or clone it to a path
without spaces (for example `~/esp/build/ESP32C5_LapTimer`) and build there.

```sh
. $IDF_PATH/export.sh
idf.py set-target esp32c5
idf.py build
idf.py -p <port> flash monitor
```

## Setting it up from the computer

Open `web/setup.html` in Chrome or Edge on a Mac or Windows computer, plug in
the timer and press Connect. From there you can:

- pick each pilot's channel
- watch the live signal
- calibrate the enter and exit levels
- set the minimum lap and smoothing
- start and stop a practice race

Close the page before FPVTrackside or RotorHazard use the timer: only one
program can have the USB port open. (Safari and iPhone browsers can't open USB
serial ports.)

![setup page](docs/setup-page-preview.png)

## Spectrum and power meter

- **Spectrum:** while the spectrum screen is showing and nothing is being timed
  (no race running, no RotorHazard or LapRF connection), the timer sweeps
  5645-5945 MHz instead of following the pilots. It shows the sweep with a
  waterfall below it and marks where the pilots' channels are. Flip to another
  screen and timing carries on.
- **Power meter:** connect the VTX by cable through an attenuator (never
  directly). Set the attenuator and calibrate once from the setup page. The
  power screens then show mW and dBm for each pilot's channel.

## Using it with FPVTrackside (RotorHazard node mode)

1. Install a RotorHazard server on the laptop and add the timer's USB serial
   port to its `SERIAL_PORTS` setting. The timer shows up as 8 nodes.
2. In FPVTrackside, add a RotorHazard timing system at `localhost` and turn its
   "Lean mode" off so the marshal screen is available.
3. Frequencies and enter/exit levels come from the server; the timer saves them.

Not tested on hardware yet.

## Using it with FPVTrackside (LapRF mode, for practice)

No other software is needed. In FPVTrackside, add a LapRF (USB) timing system
and pick the timer's serial port. FPVTrackside sends the pilots' frequencies and
starts and stops races. This mode has no marshal screen.

## References

All code in this repository is written for this project. These projects were
read to learn how things work; no code is copied from them:

- [esp-sdr](https://github.com/ESPARGOS/esp-sdr): how to capture raw I/Q from the
  ESP32-C5 radio. Its README states that the capture mechanism itself is not
  covered by copyright and may be implemented independently.
- [widscan58](https://github.com/CapnBry/widscan58): an ESP32-C5 5.8 GHz
  scanner and RotorHazard node.
- [RotorHazard](https://github.com/RotorHazard/RotorHazard): the serial node
  protocol, implemented here from its documented behaviour.
- [FPVTracksideCore](https://github.com/uewepuep/FPVTracksideCore): how
  FPVTrackside talks to LapRF and RotorHazard timers.
- [fpvDROID](https://github.com/Auburn/fpvDROID): how its sweep names signals.

## License

GPL-3.0. See [LICENSE](LICENSE).
