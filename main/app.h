/* Settings shared between the console and the radio test. GPL-3.0. */
#pragma once
#include "radio.h"

typedef struct {
    volatile unsigned mhz;
    volatile radio_rate_t rate;
    volatile unsigned samples;
    volatile bool recal; /* re-measure DC on the next capture */
} app_radio_test_t;

extern app_radio_test_t app_radio_test;

/* The mode asked for: the single-channel test, the lap timer, or the band
 * scanner. In NODE mode the scanner still takes over while the spectrum
 * screen shows and nothing is being timed (no race, no RotorHazard or LapRF
 * host); app_radio_user() says who has the radio now. */
typedef enum { APP_MODE_TEST, APP_MODE_NODE, APP_MODE_SCAN } app_mode_t;
app_mode_t app_get_mode(void);
void app_set_mode(app_mode_t mode);
app_mode_t app_radio_user(void);
