/* LapRF protocol over USB, so FPVTrackside can use the timer directly as a
 * "LapRF" timer, with no other software (practice mode). GPL-3.0.
 *
 * Written for this project from the record format FPVTrackside speaks
 * (protocol facts: docs/laprf-protocol.md). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "node.h"

typedef void (*laprf_write_fn)(const uint8_t *data, unsigned n);
void laprf_init(laprf_write_fn write);

/* 0x5A starts a LapRF packet. While one is arriving every byte belongs to it. */
#define LAPRF_SOR 0x5A
bool laprf_in_packet(void);
void laprf_byte(uint8_t b);

/* LapRF mode starts with the first valid LapRF packet and ends when another
 * protocol (RotorHazard) speaks. While on, status records go out regularly
 * and laps are sent as passing records. */
bool laprf_active(void);
void laprf_stop(void);

/* Send one lap as a passing record (LapRF mode only). */
void laprf_send_lap(const node_lap_t *lap);
