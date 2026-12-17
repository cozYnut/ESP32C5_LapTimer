# RotorHazard node protocol (as used here)

The timer appears to a RotorHazard server as one serial node processor with
8 nodes (one per pilot slot). FPVTrackside then connects to that server, which
is what gives FPVTrackside its marshal screen.

This page lists the protocol facts our code (`main/rh.c`) is written from. They
describe how RotorHazard's server talks to a serial node (node API level 36).
No RotorHazard code is used.

## Framing

- One command byte per request. Bytes 0x00-0x50 are reads; above 0x50 are writes.
- Read answer: the payload, then one checksum byte (sum of payload bytes mod 256).
- Write: command byte, payload, checksum of the payload. No answer.
- Multi-byte values are big-endian. Text answers are 16 bytes, zero padded.
- Unknown reads get no answer; unknown writes are ignored.
- `WRITE_CURNODE_INDEX` (0x7A) picks the node that the other commands address.

## Reads

| Byte | Name | Answer |
|---|---|---|
| 0x00 | address | u8 0 |
| 0x03 | frequency | u16 MHz, as last set (never 0) |
| 0x04 | RX register test | u8, 1 if the slot is tuned |
| 0x05 | lap stats | pass stats + extremums (below) |
| 0x0D | lap pass stats | u8 pass count, u16 ms since that pass, u8 RSSI now, u8 node peak, u8 pass peak, u16 loop time (us) |
| 0x0E | lap extremums | u8 flags (0x01 crossing, 0x02 the extremum is a peak), u8 pass nadir, u8 node nadir, u8 extremum RSSI, u16 ms since the extremum began, u16 its duration in ms |
| 0x11 | feature flags | u16 0 (nothing to update or flash) |
| 0x22 | revision | u16 0x25 << 8 \| API level (36). The server sends this first |
| 0x23 / 0x24 | node peak / nadir | u8 |
| 0x31 / 0x32 | enter-at / exit-at | u8 |
| 0x33 | time | u32 ms |
| 0x39 | node count | u8 8 |
| 0x3A / 0x3C | current node / slot index | u8 |
| 0x3D-0x40 | firmware version, build date, build time, processor | text |

RSSI values 0 and 255 mean "no reading" to the server, so we send 1-254.
The pass count wraps at 256; the server counts laps from its changes.

## Writes

| Byte | Name | Payload |
|---|---|---|
| 0x51 | frequency | u16 MHz (a value outside 5000-6000 turns the slot off) |
| 0x71 / 0x72 | enter-at / exit-at | u8 |
| 0x75 | status message | u16 (ignored) |
| 0x78 | force end crossing | u8 |
| 0x79 | reset paired node | u8 (ignored) |
| 0x7A | current node | u8 0-7 |
| 0x7E | jump to bootloader | u8 (ignored) |

## Sharing the port with our text commands

Our text commands start with a capital letter other than Q (0x41-0x5A without
0x51). RotorHazard never starts a command with those bytes, and while a write's
payload is arriving every byte goes to RotorHazard. So both share the port, and
the timer says nothing unless asked: log messages are off after start-up
(`LOG ON` brings them back) and laps print only after `LAPS ON`.

## The marshal history

The server builds each pilot's RSSI history from the extremums: every peak and
nadir, with when it began and how long it lasted. The timer records one each
time the RSSI turns by at least 3 units, and keeps the 8 most recent per slot
until the server reads them.
