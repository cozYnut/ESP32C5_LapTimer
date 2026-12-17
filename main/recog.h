/* Signal recognition for the spectrum screen: names what is on the band
 * (analog video, DJI, HDZero, other digital video, Wi-Fi in use or idle).
 * GPL-3.0.
 *
 * Two looks at each signal, written from the method fpvDROID describes (no
 * code taken from it):
 *  - its shape in the sweep: how wide, and flat-topped (digital) or peaked
 *    (analog FM video);
 *  - its timing, from a dwell: many short captures in a row on its centre.
 *    DJI sends in a 2.5 ms frame, so its power comes and goes with that
 *    period; HDZero sends continuously; Wi-Fi sends bursts, and an idle
 *    network only its beacons (about every 102 ms). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#define RECOG_BAND_POINTS 300 /* = SCAN_POINTS */

#define RECOG_MAX 6

typedef enum {
    SIG_UNKNOWN,
    SIG_ANALOG,
    SIG_DJI,
    SIG_HDZERO,
    SIG_DIGITAL,   /* flat block, not DJI or HDZero */
    SIG_WIFI_BUSY, /* Wi-Fi network in use */
    SIG_WIFI_IDLE, /* Wi-Fi, beacons only */
} signal_kind_t;

/* A signal found in a sweep. */
typedef struct {
    uint16_t lo_mhz, hi_mhz; /* -10 dB from its top */
    uint16_t centre_mhz;
    float peak_dbfs;
    float top_spread_db;     /* peak minus mean of its top: small = flat */
} recog_block_t;

/* What a dwell measured on one frequency. */
typedef struct {
    unsigned samples;
    float span_ms;        /* how long the dwell lasted */
    float gap_us;         /* typical time between captures */
    float noise_dbfs;     /* floor of the dwell */
    float duty;           /* share of captures with the signal on, 0-1 */
    unsigned bursts;      /* times it switched on */
    float frame_ms;       /* repeating period found, 0 if none */
    float frame_score;    /* 0-1: how clearly it repeats */
} recog_dwell_t;

typedef struct {
    recog_block_t block;
    recog_dwell_t dwell;
    signal_kind_t kind;
} recog_result_t;

/* Find up to max signals in a sweep (SCAN_POINTS dBFS values from
 * SCAN_START_MHZ, 1 MHz each), strongest first. */
unsigned recog_find_blocks(const float *sweep, recog_block_t *out, unsigned max);

/* The receiver's own noise as a dwell sees it, measured on the quietest
 * part of a sweep (radio must be ours: scanner task). NAN on failure. */
float recog_quiet_level(const float *sweep);
/* Dwell on mhz for about ms. quiet_dbfs: from recog_quiet_level (or NAN). */
bool recog_dwell(unsigned mhz, unsigned ms, float quiet_dbfs, recog_dwell_t *out);

signal_kind_t recog_classify(const recog_block_t *b, const recog_dwell_t *d);
const char *recog_name(signal_kind_t k);
/* Short label for the screen, e.g. "DJI", "WIFI 149 IDLE", "ANALOG R1". */
void recog_label(const recog_result_t *r, char *out, unsigned n);
