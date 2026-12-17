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

/* What the radio is doing: the single-channel test, or the lap timer. */
typedef enum { APP_MODE_TEST, APP_MODE_NODE } app_mode_t;
app_mode_t app_get_mode(void);
void app_set_mode(app_mode_t mode);
