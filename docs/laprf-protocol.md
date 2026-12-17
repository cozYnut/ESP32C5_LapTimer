# LapRF protocol (as used here)

In LapRF mode FPVTrackside talks to the timer directly over USB, as it would to
an ImmersionRC LapRF, with no other software. This mode has no marshal screen;
RotorHazard node mode has one.

This page lists the protocol facts our code (`main/laprf.c`) is written from.
They are taken from how FPVTrackside's open-source core (MIT licence, Timing/ImmersionRC)
reads and writes LapRF records. No code is copied.

## Packets

| Bytes | Meaning |
|---|---|
| 0x5A | start of record (SOR) |
| u16 | packet length, SOR to EOR, before escaping |
| u16 | CRC |
| u16 | record type |
| fields | signature u8, length u8, value |
| 0x5B | end of record (EOR) |

- All numbers are little-endian. Floats are 32-bit IEEE.
- **CRC:** CRC-16/ARC (polynomial 0x8005, reflected, initial value 0) over the
  whole unescaped packet, with the CRC field set to zero.
- **Escaping:** between the first and last byte, 0x5A, 0x5B and 0x5C are sent
  as 0x5C followed by the byte plus 0x40.

## Records

| Type | Name | Fields used |
|---|---|---|
| 0xDA0C | time | host sends 0x02 with no value: "what is your clock?". We answer 0x02 = u64 microseconds since start, rounded to whole ms |
| 0xDA02 | RF setup | per slot: 0x01 slot (1-8), 0x20 enable u16, 0x23 threshold float, 0x24 gain u16, 0x25 frequency u16. A request with only slot fields asks for the setup back |
| 0xDA07 | settings | 0x26 minimum lap ms u32, 0x22 status interval ms u16 |
| 0xDA04 | state control | 0x20 u8: 1 start race, 0 stop |
| 0xDA09 | passing (we send) | 0x01 slot u8, 0x21 passing number u32, 0x22 peak u16, then 0x02 time u64 us. The time must be last: FPVTrackside files the record when it reads it |
| 0xDA0A | status (we send) | 0x21 input voltage mV u16, then per slot 0x01 slot and 0x22 RSSI float, 0x03 flags u16 |

## How FPVTrackside uses it

- **Finding the port:** it opens each serial port at 115200 with DTR and RTS on,
  sends a time request and waits 2 s for a valid answer.
- **Race start:** it sets the minimum lap time and asks for the clock twice. It
  works out the clock's start from those answers, then sends "start race".
  Passing times are read against that.
- **Timeout:** if nothing arrives for 5 s, it treats the timer as gone. We send
  a status record every 500 ms (or the interval it asks for) while in LapRF mode.
- **RSSI:** shown on a 500-3000 scale. We map our 0-255 RSSI to 500 + 10 x RSSI.
- **Thresholds and gains:** LapRF's own threshold and gain values are not used.
  The timer's enter and exit levels are its own settings.

## Sharing the port

LapRF packets begin with 0x5A ('Z'). That is why no text command starts with Z.
The first valid LapRF packet turns LapRF mode on, and the first RotorHazard
command turns it off.

## To check on hardware

On some systems, opening the port with DTR and RTS on can reset the ESP32-C5's
USB-Serial/JTAG. If FPVTrackside's port probe restarts the timer, that has to be
handled before LapRF mode can work.
