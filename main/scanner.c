/* Band scanner. GPL-3.0. See scanner.h.
 *
 * Each step tunes to a centre, captures 1024 samples at 40 MS/s (+-20 MHz)
 * and keeps the middle 20 MHz of its spectrum as 20 one-MHz points.
 * Fifteen steps 20 MHz apart cover the band. The first board test kept
 * 30 MHz and the receive filter's roll-off made a dip at every step edge,
 * which hid channels near them (e.g. 5765, 5825 MHz). */
#include "scanner.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "dsp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include "radio.h"

#define STEP_MHZ 20
#define STEPS (SCAN_POINTS / STEP_MHZ)
#define CAPTURE_N 1024
#define CAPTURE_RATE RADIO_RATE_40M
#define NFFT 256
#define BIN_HZ (40000000.0f / NFFT)

static float *spectrum; /* NFFT */
static float *building; /* SCAN_POINTS */
static float *sweep;    /* SCAN_POINTS, last complete */
static uint8_t *fall;   /* SCAN_ROWS x SCAN_POINTS ring */
static unsigned fall_head, fall_rows;
static uint32_t sweeps;
static volatile bool want_running, is_running;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

/* Recognition: every RECOG_EVERY sweeps, dwell on the strongest signals. */
#define RECOG_EVERY 3
#define RECOG_SIGNALS 4
#define RECOG_DWELL_MS 120
static recog_result_t signals[RECOG_SIGNALS];
static unsigned signal_count;
static volatile unsigned dwell_req_mhz, dwell_req_ms;

unsigned scanner_get_signals(recog_result_t *out, unsigned max) {
    taskENTER_CRITICAL(&mux);
    unsigned n = signal_count < max ? signal_count : max;
    memcpy(out, signals, n * sizeof(*out));
    taskEXIT_CRITICAL(&mux);
    return n;
}

void scanner_request_dwell(unsigned mhz, unsigned ms) {
    dwell_req_ms = ms;
    dwell_req_mhz = mhz;
}

static void print_dwell(unsigned mhz, const recog_dwell_t *d) {
    printf("DWELL %u MHz: %u captures in %.1f ms (one every %.0f us), floor %.1f dBFS, on %.0f%%, %u bursts, "
           "frame %.2f ms (score %.2f)\n",
           mhz, d->samples, (double)d->span_ms, (double)d->gap_us, (double)d->noise_dbfs, (double)(d->duty * 100),
           d->bursts, (double)d->frame_ms, (double)d->frame_score);
}

/* A name, once given, holds for HOLD_MS on the same frequency (+-3 MHz),
 * so one unclear reading doesn't blank the label. */
#define HOLD_SLOTS 8
#define HOLD_MS 4000
static struct {
    uint16_t mhz;
    uint8_t kind;
    int64_t until_us;
} held[HOLD_SLOTS];

static signal_kind_t hold_kind(unsigned mhz, signal_kind_t kind) {
    int64_t now = esp_timer_get_time();
    int found = -1, oldest = 0;
    for (int i = 0; i < HOLD_SLOTS; i++) {
        if (held[i].mhz && abs((int)held[i].mhz - (int)mhz) <= 3 && held[i].until_us > now) found = i;
        if (held[i].until_us < held[oldest].until_us) oldest = i;
    }
    if (kind != SIG_UNKNOWN) {
        int i = found >= 0 ? found : oldest;
        held[i].mhz = (uint16_t)mhz;
        held[i].kind = (uint8_t)kind;
        held[i].until_us = now + HOLD_MS * 1000LL;
        return kind;
    }
    return found >= 0 ? (signal_kind_t)held[found].kind : kind;
}

static void recognise(void) {
    recog_block_t blocks[RECOG_SIGNALS];
    recog_result_t found[RECOG_SIGNALS];
    unsigned n = recog_find_blocks(building, blocks, RECOG_SIGNALS);
    float quiet = n ? recog_quiet_level(building) : NAN;
    for (unsigned i = 0; i < n && want_running; i++) {
        found[i].block = blocks[i];
        if (!recog_dwell(blocks[i].centre_mhz, RECOG_DWELL_MS, quiet, &found[i].dwell)) memset(&found[i].dwell, 0, sizeof(found[i].dwell));
        found[i].kind = hold_kind(blocks[i].centre_mhz, recog_classify(&blocks[i], &found[i].dwell));
        vTaskDelay(1);
    }
    if (!want_running) return;
    taskENTER_CRITICAL(&mux);
    memcpy(signals, found, n * sizeof(found[0]));
    signal_count = n;
    taskEXIT_CRITICAL(&mux);
}

void scanner_set_running(bool run) {
    want_running = run;
}
bool scanner_running(void) {
    return is_running;
}

bool scanner_get_sweep(float *out, uint32_t *count) {
    taskENTER_CRITICAL(&mux);
    bool have = sweeps != 0;
    if (have) memcpy(out, sweep, SCAN_POINTS * sizeof(float));
    if (count) *count = sweeps;
    taskEXIT_CRITICAL(&mux);
    return have;
}

const uint8_t *scanner_waterfall_row(unsigned k) {
    if (!fall || k >= fall_rows) return NULL;
    return fall + ((fall_head + SCAN_ROWS - 1 - k) % SCAN_ROWS) * SCAN_POINTS;
}

/* Power in one MHz around offset_mhz from the centre, from the FFT bins. The
 * DC bin and the one either side are skipped (the receiver's leftover DC
 * and its window skirt). */
static float mhz_power(int offset_mhz) {
    float lo = (offset_mhz - 0.5f) * 1e6f / BIN_HZ + NFFT / 2, hi = (offset_mhz + 0.5f) * 1e6f / BIN_HZ + NFFT / 2;
    double acc = 0;
    int n = 0;
    for (int k = (int)ceilf(lo); k < (int)ceilf(hi); k++) {
        if (abs(k - NFFT / 2) <= 1 || k < 0 || k >= NFFT) continue;
        acc += powf(10.0f, spectrum[k] / 10.0f);
        n++;
    }
    /* Per-MHz power: scale the bins we summed up to the whole MHz. */
    if (!n) return -150.0f;
    acc *= (1e6f / BIN_HZ) / n;
    return acc > 1e-15 ? 10.0f * log10f((float)acc) : -150.0f;
}

/* Each step's response falls off towards its edges (3-7 dB where two steps
 * meet, board test). The noise floor has the same shape, so the median over
 * the band's steps of each offset in a step, against the middle offsets,
 * learns it (slowly, so a few signals don't move it), and it is taken out. */
static float step_shape[STEP_MHZ];
static bool step_shape_ok;

static int cmp_f(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

static void flatten(float *pts) {
    float med[STEP_MHZ], col[STEPS];
    for (int m = 0; m < STEP_MHZ; m++) {
        for (int s = 0; s < STEPS; s++) col[s] = pts[s * STEP_MHZ + m];
        qsort(col, STEPS, sizeof(float), cmp_f);
        med[m] = col[STEPS / 2];
    }
    float mid = 0;
    for (int m = STEP_MHZ / 2 - 3; m < STEP_MHZ / 2 + 3; m++) mid += med[m];
    mid /= 6;
    for (int m = 0; m < STEP_MHZ; m++) {
        float shape = med[m] - mid;
        if (shape > 0) shape = 0; /* only ever lift the edges */
        step_shape[m] = step_shape_ok ? 0.9f * step_shape[m] + 0.1f * shape : shape;
    }
    step_shape_ok = true;
    for (int s = 0; s < STEPS; s++)
        for (int m = 0; m < STEP_MHZ; m++) pts[s * STEP_MHZ + m] -= step_shape[m];
}

static void scan_task(void *arg) {
    for (;;) {
        if (!want_running) {
            is_running = false;
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        is_running = true;
        /* The waterfall (16.8 KB) is taken the first time the spectrum
         * runs, not at boot; without it the scanner still runs, the
         * screen just shows no history. */
        if (!fall) fall = calloc(SCAN_ROWS, SCAN_POINTS);
        if (dwell_req_mhz) { /* bench test from the console */
            unsigned mhz = dwell_req_mhz, ms = dwell_req_ms;
            dwell_req_mhz = 0;
            recog_dwell_t d;
            float quiet = sweeps ? recog_quiet_level(sweep) : NAN;
            if (recog_dwell(mhz, ms, quiet, &d)) print_dwell(mhz, &d);
            else printf("ERR dwell failed\n");
        }
        bool complete = true;
        for (unsigned s = 0; s < STEPS && want_running; s++) {
            /* Step s covers SCAN_START + 20 s .. +19; its centre is +10. */
            unsigned centre = SCAN_START_MHZ + s * STEP_MHZ + STEP_MHZ / 2;
            const uint32_t *words;
            if (radio_tune(centre, false) != ESP_OK ||
                radio_capture(CAPTURE_N, CAPTURE_RATE, &words, NULL) != ESP_OK ||
                !dsp_spectrum(words, CAPTURE_N, NFFT, spectrum)) {
                complete = false;
                continue;
            }
            for (int m = 0; m < STEP_MHZ; m++) building[s * STEP_MHZ + m] = mhz_power(m - STEP_MHZ / 2);
            vTaskDelay(1); /* let the screen and USB run */
        }
        if (!complete || !want_running) continue;
        flatten(building);
        if (fall) {
            uint8_t *row = fall + fall_head * SCAN_POINTS;
            for (unsigned k = 0; k < SCAN_POINTS; k++) row[k] = scanner_level(building[k]);
        }
        taskENTER_CRITICAL(&mux);
        memcpy(sweep, building, SCAN_POINTS * sizeof(float));
        if (fall) {
            fall_head = (fall_head + 1) % SCAN_ROWS;
            if (fall_rows < SCAN_ROWS) fall_rows++;
        }
        sweeps++;
        taskEXIT_CRITICAL(&mux);
        if (sweeps % RECOG_EVERY == 0) recognise();
    }
}

esp_err_t scanner_start(void) {
    spectrum = malloc(NFFT * sizeof(float));
    building = malloc(SCAN_POINTS * sizeof(float));
    sweep = malloc(SCAN_POINTS * sizeof(float));
    if (!spectrum || !building || !sweep) return ESP_ERR_NO_MEM;
    return xTaskCreate(scan_task, "scan", 4096, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
