/* Screens. They only display; the BOOT button flips to the next one. GPL-3.0. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    SCREEN_RADIO_TEST, /* milestone 2: one channel's level and spectrum */
    SCREEN_RACE,
    SCREEN_SIGNAL,
    SCREEN_SPECTRUM,
    SCREEN_CHANNELS,
    SCREEN_SETTINGS,
    SCREEN_POWER_TABLE,
    SCREEN_POWER_GAUGE,
    SCREEN_COUNT
} screen_t;

#define UI_SPECTRUM_BARS 64

/* What the radio test measured last. */
typedef struct {
    bool ok;                  /* radio started and the last capture worked */
    char error[32];           /* why not, when !ok */
    unsigned mhz;             /* tuned frequency */
    uint32_t rate_hz;         /* sample rate */
    float total_dbfs;         /* all samples, DC removed */
    float channel_dbfs;       /* within +-5 MHz of the tuned frequency */
    float bars[UI_SPECTRUM_BARS]; /* spectrum, dBFS, low to high frequency */
    uint32_t capture_us;
    uint32_t captures;
} ui_radio_status_t;

esp_err_t ui_start(void);
void ui_next_screen(void);
void ui_set_screen(screen_t s);
screen_t ui_screen(void);
const char *ui_screen_name(screen_t s);
/* Hand the UI a new radio test result (copied). */
void ui_set_radio_status(const ui_radio_status_t *s);
