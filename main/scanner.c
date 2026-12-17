/* Band scanner. GPL-3.0. See scanner.h.
 *
 * Each step tunes to a centre, captures 2048 samples at 40 MS/s (+-20 MHz)
 * and keeps the middle 30 MHz of its spectrum, where the receive filter is
 * flat, as 30 one-MHz points. Ten steps 30 MHz apart cover the band. */
#include "scanner.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "dsp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "radio.h"

#define STEP_MHZ 30
#define STEPS (SCAN_POINTS / STEP_MHZ)
#define CAPTURE_N 2048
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
 * DC bin is skipped (the receiver's leftover DC sits there). */
static float mhz_power(int offset_mhz) {
    float lo = (offset_mhz - 0.5f) * 1e6f / BIN_HZ + NFFT / 2, hi = (offset_mhz + 0.5f) * 1e6f / BIN_HZ + NFFT / 2;
    double acc = 0;
    int n = 0;
    for (int k = (int)ceilf(lo); k < (int)ceilf(hi); k++) {
        if (k == NFFT / 2 || k < 0 || k >= NFFT) continue;
        acc += powf(10.0f, spectrum[k] / 10.0f);
        n++;
    }
    /* Per-MHz power: scale the bins we summed up to the whole MHz. */
    if (!n) return -150.0f;
    acc *= (1e6f / BIN_HZ) / n;
    return acc > 1e-15 ? 10.0f * log10f((float)acc) : -150.0f;
}

static void scan_task(void *arg) {
    for (;;) {
        if (!want_running) {
            is_running = false;
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        is_running = true;
        bool complete = true;
        for (unsigned s = 0; s < STEPS && want_running; s++) {
            /* Step s covers SCAN_START + 30 s .. +29; its centre is +15. */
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
        uint8_t *row = fall + fall_head * SCAN_POINTS;
        for (unsigned k = 0; k < SCAN_POINTS; k++) row[k] = scanner_level(building[k]);
        taskENTER_CRITICAL(&mux);
        memcpy(sweep, building, SCAN_POINTS * sizeof(float));
        fall_head = (fall_head + 1) % SCAN_ROWS;
        if (fall_rows < SCAN_ROWS) fall_rows++;
        sweeps++;
        taskEXIT_CRITICAL(&mux);
    }
}

esp_err_t scanner_start(void) {
    spectrum = malloc(NFFT * sizeof(float));
    building = malloc(SCAN_POINTS * sizeof(float));
    sweep = malloc(SCAN_POINTS * sizeof(float));
    fall = calloc(SCAN_ROWS, SCAN_POINTS);
    if (!spectrum || !building || !sweep || !fall) return ESP_ERR_NO_MEM;
    return xTaskCreate(scan_task, "scan", 4096, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
