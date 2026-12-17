/* Band scanner: sweeps 5645-5945 MHz for the spectrum screen. GPL-3.0.
 * It only runs while nothing is being timed (see app.h), because the radio
 * can't hop over the pilots and sweep at the same time. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define SCAN_START_MHZ 5645
#define SCAN_POINTS 300     /* one per MHz: 5645 .. 5944 */
#define SCAN_ROWS 56        /* waterfall history */

esp_err_t scanner_start(void);
void scanner_set_running(bool run);
bool scanner_running(void);

/* The last full sweep, dBFS per MHz. Returns false before the first one. */
bool scanner_get_sweep(float *out, uint32_t *sweeps);
/* Waterfall row k (0 = newest), SCAN_POINTS levels 0-255 (0 = -100 dBFS,
 * 255 = -15 dBFS). NULL if not there yet. Read-only. */
const uint8_t *scanner_waterfall_row(unsigned k);
/* Level byte for a dBFS value, as in the waterfall. */
static inline uint8_t scanner_level(float dbfs) {
    float v = (dbfs + 100.0f) * 3.0f;
    return v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)v;
}

/* Signals recognised in recent sweeps (recog.h), strongest first. */
#include "recog.h"
unsigned scanner_get_signals(recog_result_t *out, unsigned max);
/* Bench test: dwell on mhz for ms and print what it measured (console),
 * next time the scanner runs. */
void scanner_request_dwell(unsigned mhz, unsigned ms);
