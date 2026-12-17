# ESP32-C5 raw receive: the facts we rely on

The ESP32-C5 has no documented API for reading raw radio samples. The
[esp-sdr](https://github.com/ESPARGOS/esp-sdr) project found a way, through the
PHY's RF test ("cert test") library and a sample-dump engine. esp-sdr's README
says the capture mechanism is not covered by copyright and may be implemented
independently. This page lists the facts we use, so our own code
(`main/radio.c`) can be written from them. All of them are tied to the PHY
library shipped with ESP-IDF v5.5.5 (esp-sdr found them on a 6.2 development
commit; the C5 PHY functions used here are the same in v5.5.5): another ESP-IDF version may change symbol names, offsets or behaviour.

## Build settings

- `CONFIG_ESP_PHY_ENABLE_CERT_TEST=y` links the RF test library, which provides
  the dump trigger `adctrig`. That library calls a function `cmd_parse`, which the
  application must provide (a stub returning -1 is enough).
- `CONFIG_ESP_PHY_DEBUG=y` exports the private PHY functions listed below.
- Wi-Fi IRAM optimisations off, to leave internal RAM for the dump bank.

## Memory

- The dump engine writes samples into SRAM at `0x40830000`, at most 16380 32-bit
  words per capture.
- While it runs, the modem owns the whole 128 KiB bank `0x40820000`-`0x40840000`.
  That range must be reserved from the heap (`SOC_RESERVE_MEMORY_REGION`), and
  the linker must keep code, data and BSS below `0x40820000`.
- The SRAM owner register at `0x60095004` is changed by a capture: save it before
  and write it back after.

## Radio start

1. Start Wi-Fi with no interface (`WIFI_MODE_NULL`), power save off, promiscuous
   mode on, any channel. This powers and calibrates the PHY.
2. Enable the BT modem clock (`modem_clock_module_enable(PERIPH_BT_MODULE)`).
   The dump setup touches a register in the BT block; without that clock every
   access waits about 0.8 ms for a bus timeout.

## Tuning to a frequency

- `phy_set_chanfreq(mhz, mode)` tunes the receiver directly in MHz (any value,
  not only Wi-Fi channels). `mode` 0 is the normal 20 MHz receive mode.
- Then put the radio in receive: `phy_stop_tx_tone(1)`, `phy_pbus_workmode()`,
  `phy_pbus_xpd_tx_off()`, `phy_pbus_xpd_rx_on(1)`, `phy_set_rxclk_en(1)`.
- Receive DC offset is calibrated by the PHY only at its own reference
  channels. For a clean picture at another LO, re-measure DC at that LO:
  - Hook `phy_chip_set_chan_ana` (link with `--wrap`) so that while we measure,
    the PHY's internal retune goes to our frequency instead of its reference.
  - Clear the manual-gain bit, bit 23 of `0x600a702c`, so the measurement can
    sweep gain.
  - In `phy_param`: byte 42 says the band (non-zero for 5 GHz); the 32-bit flags
    word at offset 148 has bits `0x280` that must be cleared before, and `0x480`
    set after.
  - 5 GHz: `phy_set_rx_gain_cal_dc(0, 1, phy_param + 384, phy_param + 912)`.
    2.4 GHz: `phy_set_rx_gain_cal_dc(0, 1, phy_param + 312, phy_param + 896)`,
    `phy_adc_rate_cal_rxdc()`, `phy_set_rx_gain_cal_dc(1, 1, phy_param + 348,
    phy_param + 904)`.
  - Then `phy_set_rx_gain_table(mhz, 0)`.
  - This is not the loopback IQ calibration, which would transmit a tone.
  - Hold the PHY lock (`phy_get_lock()`) while doing it.

## Capturing

- `adctrig(n - 1, 0, 0, rate_code * 2, 0, 0, 0, 0, 0)` captures `n` words and
  returns when done.
- Rate codes: 0 = 80, 1 = 40, 2 = 20, 3 = 10, 4 = 8, 5 = 4 MS/s.
- Each word holds one complex sample: I is a signed 10-bit value in bits 0-9,
  Q a signed 10-bit value in bits 10-19.
- To detect a short or overrun capture, fill the buffer with a known pattern
  before and check that no word kept it, and put a guard pattern after the last
  word and check it is unchanged.

## Not used yet

- Analog low-pass setting: I2C block `0x67`, host 1, registers 6 and 7, low 6
  bits (0 = widest).
- Digital filter mode: `phy_rx_filter_mode(0 | 4 | 8 | 12)`.

## Static RAM limit

Code, `.data` and `.bss` must end below 0x40820000 (`main/radio_bank.ld` fails
the link otherwise). With Wi-Fi linked in, about 9 KB is left under the bank,
so large buffers go on the heap, which never hands out the reserved bank.

## Reusing a DC measurement (5 GHz)

A 5 GHz DC measurement writes two tables in `phy_param`: 272 bytes at +384 and
56 bytes at +912. The gain-table load (`phy_set_rx_gain_table`) reads them.
Saving those bytes after a measurement and writing them back before the next
tune to the same frequency (then `phy_chip_set_chan_ana` and the gain-table
load) stands in for measuring again, so hopping over 8 channels doesn't
re-measure at every hop. widscan58 found these offsets by comparing
`phy_param` across calibrations; it also restores 14 bytes of IQ correction at
+222, which we don't touch because we never re-measure IQ.

## Spectrum direction (measured on the board)

The captured I/Q has the spectrum mirrored: a VTX on 5806 MHz with the
receiver tuned to 5815 MHz showed 9 MHz *below* the tune, not above it.
`dsp_spectrum` negates Q (conjugates) to put it right. Total power, which
the lap timer uses, doesn't depend on the direction. Restoring the DC tables
alone is enough before the channel setup; the analog setup and gain-table load
that were here first cost ~4 ms a hop and were dropped.
