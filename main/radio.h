/* Raw receive on the ESP32-C5's own radio. GPL-3.0.
 * How it works, and what it relies on: docs/c5-radio-facts.md. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* Sample rates the dump engine offers. */
typedef enum {
    RADIO_RATE_80M = 0,
    RADIO_RATE_40M = 1,
    RADIO_RATE_20M = 2,
    RADIO_RATE_10M = 3,
    RADIO_RATE_8M = 4,
    RADIO_RATE_4M = 5,
} radio_rate_t;

#define RADIO_MAX_SAMPLES 16380u

/* Each captured word holds one complex sample: I is a signed 10-bit value in
 * bits 0-9, Q in bits 10-19. Full scale is about +-512. */
static inline int radio_word_i(uint32_t w) {
    return (int32_t)(w << 22) >> 22;
}
static inline int radio_word_q(uint32_t w) {
    return (int32_t)(w << 12) >> 22;
}

/* Start Wi-Fi with no interface so the PHY is powered and calibrated, then
 * get the receiver ready. Call once, before anything else here. */
esp_err_t radio_init(void);

/* Tune the receiver to mhz (whole MHz, e.g. 5658). Re-measures receive DC at
 * that frequency the first time it is used (and when recal is true). */
esp_err_t radio_tune(unsigned mhz, bool recal);
unsigned radio_frequency(void);

/* DC measurements at 5 GHz are kept per frequency (24 most recent) and put
 * back on the next tune there. Forget them all, e.g. after a big temperature
 * change. Stats: how many tunes measured, how many reused a measurement. */
void radio_forget_dc(void);
void radio_dc_stats(uint32_t *measures, uint32_t *restores);

/* Tune timing since the last call (count, average and worst in us); resets. */
void radio_tune_stats(uint32_t *count, uint32_t *avg_us, uint32_t *max_us);

/* Receive gain: manual (fixed code, default 45, capped at the highest code
 * the PHY calibrated) or the PHY's automatic gain. RSSI needs manual. */
void radio_set_gain(bool manual, unsigned code);
void radio_get_gain(bool *manual, unsigned *code, unsigned *max_code);

/* Capture n raw samples (n <= RADIO_MAX_SAMPLES) at rate. On success *words
 * points at the samples, valid until the next capture. Returns
 * ESP_ERR_TIMEOUT on a short capture, ESP_ERR_INVALID_SIZE on an overrun.
 * *elapsed_us gets the time the capture took (may be NULL). */
esp_err_t radio_capture(unsigned n, radio_rate_t rate, const uint32_t **words, uint32_t *elapsed_us);

/* Sample rate in Hz for a rate code. */
uint32_t radio_rate_hz(radio_rate_t rate);
