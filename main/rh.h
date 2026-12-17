/* RotorHazard node protocol over USB, so a RotorHazard server on the laptop
 * can use the timer as an 8-node timer (and FPVTrackside, through that
 * server, gets marshalling). GPL-3.0.
 *
 * Written for this project from the protocol as RotorHazard's server speaks
 * it (protocol facts: docs/rotorhazard-node-protocol.md). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Send bytes back to the host (set once by the USB code). */
typedef void (*rh_write_fn)(const uint8_t *data, unsigned n);
void rh_init(rh_write_fn write);

/* true while a write command's payload is still arriving: every byte then
 * belongs to RotorHazard. */
bool rh_busy(void);
/* One byte from the host. now_ms: ms since boot. */
void rh_byte(uint8_t b, uint32_t now_ms);
/* Called regularly: drop a write whose payload stopped arriving. */
void rh_poll(uint32_t now_ms);
/* ms since boot of the server's last command (0: never). */
uint32_t rh_last_command_ms(void);
