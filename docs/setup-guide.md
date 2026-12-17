# Setup guide

From an unopened board to timing laps in FPVTrackside. Steps marked
**(first time)** are needed once.

## 1. What you need

- The Waveshare ESP32-C5-LCD-1.47 board and a USB-C data cable.
- A Mac or Windows laptop.
- For races with marshalling: a RotorHazard server on the laptop.
  For practice: FPVTrackside alone is enough.
- For the power meter: SMA cable and an attenuator (30-40 dB) between the VTX
  and the board. Never connect a VTX straight to the board.

## 2. Build and flash (first time)

The firmware is built with ESP-IDF **v5.5.5**. Each push also builds it on
GitHub (Actions, "firmware" artifact).

1. Install ESP-IDF v5.5.5 for the ESP32-C5. Espressif's installer does this:
   EIM on Mac or Windows, or `install.sh esp32c5` from a clone of the v5.5.5 tag.
2. Copy the project to a path **without spaces**. ESP-IDF can't build in
   `Codes and apps/...`. For example:
   `git clone https://github.com/cozYnut/ESP32C5_LapTimer ~/esp/build/ESP32C5_LapTimer`
3. Build and flash:
   ```sh
   . $IDF_PATH/export.sh          # Windows: the ESP-IDF command prompt
   cd ~/esp/build/ESP32C5_LapTimer
   idf.py set-target esp32c5
   idf.py build
   idf.py -p /dev/cu.usbmodem101 flash   # Windows: -p COM5 (your port)
   ```
   If flashing doesn't start, hold BOOT, tap RESET, release BOOT, and try again.

The board's factory firmware is backed up, so it can be put back if wanted.

## 3. First checks on the board

1. The screen lights up on the race screen. If it is mirrored, upside down, has
   inverted colours or is shifted, note which: these are single settings in
   `main/display.c` and `main/board.h`.
2. Press BOOT: the screen changes. Press it nine times to come back round:
   1. Race
   2. Signal (S1)
   3. Signal trace (S2)
   4. Spectrum
   5. Channels
   6. Settings
   7. Power table
   8. Power gauge
   9. Radio test

   If nothing happens, BOOT isn't on GPIO28.

   On the race screen, press BOOT twice quickly to start a race, and twice
   again to stop it. A single press there moves on after a short pause
   (0.4 s) while the timer waits for a possible second press. When
   FPVTrackside or RotorHazard is connected, they start and stop the race
   and the double press does nothing.
3. Open a serial terminal at 115200 and type `HELP` (in capitals). For the
   radio test, type `MODE TEST` and `FREQ 5800`, then switch a VTX on 5800 on
   and off nearby. The level on the radio test screen should jump.
   `MODE NODE` goes back to timing.

## 4. Set up pilots and calibrate

1. Open `web/setup.html` in Chrome or Edge and press Connect.
2. Pick each pilot's channel.
3. Press **Reset peaks**, fly each quad through the gate a few times, then press
   **Set from peak** on each row.
4. Set the minimum lap time. Try a practice race with Start/Stop.
5. Close the page (only one program can use the USB port).

## 5a. Races with marshalling: RotorHazard + FPVTrackside

1. **(first time)** Install RotorHazard on the laptop.
2. In its `config.json`, add the timer's port to `SERIAL_PORTS`, for example
   `["/dev/cu.usbmodem101"]` on a Mac or `["COM5"]` on Windows.
3. Start RotorHazard. It finds 8 nodes. Set frequencies and enter/exit levels
   there, or keep the ones the setup page saved.
4. In FPVTrackside, add a RotorHazard timing system at `localhost`, and turn
   **Lean mode off** so the marshal screen appears.

## 5b. Practice: FPVTrackside alone (LapRF mode)

1. In FPVTrackside, add a **LapRF (USB)** timing system and pick the timer's port.
2. FPVTrackside sends the pilots' frequencies and starts and stops races. The
   settings screen shows LINK = LAPRF.

There is no marshal screen in this mode.

## 6. Spectrum and recognition

Flip to the spectrum screen while no race is running and nothing is connected
for timing. The timer sweeps 5645-5945 MHz and names the signals it finds. See
`docs/signal-recognition.md`. Its first section is a short test to run once,
with a DJI unit if you have one.

## 7. Power meter

1. Connect the VTX through the attenuator.
2. In the setup page, enter the attenuator's dB and save.
3. With a VTX of known power (for example 25 mW = 14 dBm) on a pilot's channel,
   choose that pilot, enter the dBm and press **Calibrate**.
4. The power screens show mW and dBm from then on.

## Troubleshooting

| Problem | What to try |
|---|---|
| FPVTrackside can't find the timer in LapRF mode | Close the setup page and any serial terminal. If the timer restarts each time FPVTrackside opens the port, report it: the port probe may reset the board |
| The timer restarts when a program opens or closes the port | Tested on the board: opening the port with DTR and RTS both on does not reset it, but dropping both lines together can (the chip's USB reset). In a terminal program, leave DTR and RTS on |
| RotorHazard finds no nodes | Check the port name in `SERIAL_PORTS`, and that nothing else has the port open |
| Laps missed or doubled | Recalibrate from the setup page. Raise the minimum lap. Lower Smoothing for faster quads |
| Commands do nothing in a terminal | Type them in capitals and end with Enter |
| RSSI reads high on every channel | Type `INFO`: gain should say `manual 45`. `GAIN 45` sets it back |
| The spectrum screen stays empty | Type `INFO` and check `largest block`: the scanner needs about 4 KB, its waterfall another 17 KB |
