# Signal recognition

The spectrum screen names what it finds: analog video (with its channel), DJI,
HDZero, other digital video, and 5 GHz Wi-Fi (with its channel, in use or idle).
The method follows what fpvDROID's README describes. No fpvDROID code is used
(parts of it are GPL-2.0-only).

## How it decides

Every third sweep, the scanner takes the 4 strongest signals and looks at each
in two ways.

1. **Shape in the sweep** (`recog_find_blocks`): a signal is where the sweep
   stands 10 dB over the band's floor. Its width is measured 10 dB down from its
   top. "Spread" is the top minus the average over that width: under 3 dB is
   flat (digital), more is peaked (analog FM video).
2. **Timing** (`recog_dwell`): 120 ms of back-to-back short captures (512
   samples, 20 MS/s) on the signal's centre. "On" means 6 dB over the receiver's
   own noise, which is measured the same way on the quietest part of the band.
   From the dwell come the share of time on, the number of bursts, and any
   repeating frame (1.5-12 ms, from an on/off timeline in 0.25 ms steps).

| Result | Rule |
|---|---|
| DJI | repeats with a 2.0-3.0 ms frame (DJI uses 2.5 ms) |
| Wi-Fi | 14-22 MHz wide, centred on a Wi-Fi channel (132-177), on less than 90% of the time. Under 5% is **idle** (beacons only), otherwise **in use** |
| (not on all the time) | anything else on less than 90% of the time is not named |
| Analog | on all the time, under 10 MHz wide (one short capture of FM video is a 1-6 MHz spike, mostly 1-2) |
| HDZero | on all the time, 10-31 MHz wide, within 3 MHz of an HDZero channel (R1-R8, F2, F4) |
| Digital | on all the time, 10-31 MHz wide, none of the above |

An HDZero label names the nearest Raceband channel within 6 MHz first.

Board test, 2026-12-17: an analog VTX and an HDZero VTX on R1-R8. Width
separated them; the flatness of the top didn't (HDZero's spread was
2.1-5.1 dB, analog's about the same), so flatness is no longer used. A name
holds 4 s on the same frequency. Widths bridge a dip of up to 3 points (a
step edge), and the sweep takes out each step's edge roll-off, which it
learns from the noise floor.

## Feasibility test (to do on the board first)

The plan's main risk is timing: one capture is only about 26 µs, and nobody has
measured how fast the C5 can repeat captures. To see whether a 2.5 ms frame
shows up:

1. Connect with the setup page closed, using any serial terminal at 115200.
2. `MODE SCAN`, then wait a few seconds for sweeps.
3. With a DJI air unit on, `DWELL <its MHz> 500`. The answer gives:
   - how often a capture was taken ("one every N us"), which should be well
     under 1000 µs;
   - the share of time on;
   - the frame found, which should be about 2.5 ms.
4. Do the same with an HDZero VTX (on close to 100%, no frame) and next to a
   Wi-Fi router (bursts).
5. `SIGNALS` prints what recognition decided for the strongest signals.

If the captures come too slowly, the frame can't be seen. Then DJI falls back
to "digital", and the frame search needs a different capture method.
