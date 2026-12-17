/* Screens. They only display; the BOOT button flips to the next one. GPL-3.0.
 * Style: dark background, white text, one colour per pilot (race style B). */
#include "ui.h"

#include <stdio.h>
#include <string.h>
#include "display.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define BG      RGB(11, 13, 16)
#define CARD    RGB(26, 29, 34)
#define WHITE   RGB(255, 255, 255)
#define GREY    RGB(170, 170, 170)
#define ACCENT  RGB(66, 212, 244)
#define WARN    RGB(245, 130, 49)
#define REFRESH_MS 100

static const char *const names[SCREEN_COUNT] = {
    "RADIO TEST", "RACE", "SIGNAL", "SPECTRUM", "CHANNELS", "SETTINGS", "POWER", "POWER GAUGE",
};

static volatile screen_t current = SCREEN_RADIO_TEST;
static portMUX_TYPE status_mux = portMUX_INITIALIZER_UNLOCKED;
static ui_radio_status_t radio_status;

const char *ui_screen_name(screen_t s) {
    return s < SCREEN_COUNT ? names[s] : "?";
}
screen_t ui_screen(void) {
    return current;
}
void ui_set_screen(screen_t s) {
    if (s < SCREEN_COUNT) current = s;
}
void ui_next_screen(void) {
    current = (screen_t)((current + 1) % SCREEN_COUNT);
}
void ui_set_radio_status(const ui_radio_status_t *s) {
    taskENTER_CRITICAL(&status_mux);
    radio_status = *s;
    taskEXIT_CRITICAL(&status_mux);
}

static void header(const char *title) {
    gfx_text(10, 8, title, WHITE, 2);
}

/* Radio test: frequency, channel level, and the captured spectrum as bars. */
static void paint_radio_test(void *ctx) {
    const ui_radio_status_t *r = ctx;
    char line[40];
    header("RADIO TEST");
    if (!r->ok) {
        gfx_text(10, 40, r->error[0] ? r->error : "STARTING...", WARN, 2);
        return;
    }
    snprintf(line, sizeof(line), "%u MHZ", r->mhz);
    gfx_text(DISPLAY_W - 10 - gfx_text_width(line, 2), 8, line, ACCENT, 2);
    snprintf(line, sizeof(line), "%.1f", (double)r->channel_dbfs);
    gfx_text(10, 34, line, WHITE, 4);
    gfx_text(10, 66, "DBFS IN +-5 MHZ", GREY, 1);
    snprintf(line, sizeof(line), "ALL %.1f  %u US", (double)r->total_dbfs, (unsigned)r->capture_us);
    gfx_text(DISPLAY_W - 10 - gfx_text_width(line, 1), 66, line, GREY, 1);

    /* Spectrum bars: -90 dBFS at the bottom, -10 at the top. */
    const int x0 = 10, y0 = 80, h = 82, w = (DISPLAY_W - 20) / UI_SPECTRUM_BARS;
    gfx_fill(x0, y0, w * UI_SPECTRUM_BARS, h, CARD);
    for (int k = 0; k < UI_SPECTRUM_BARS; k++) {
        float v = (r->bars[k] + 90.0f) / 80.0f;
        if (v < 0) v = 0;
        if (v > 1) v = 1;
        int bh = (int)(v * h);
        gfx_fill(x0 + k * w, y0 + h - bh, w - 1, bh, k == UI_SPECTRUM_BARS / 2 ? WARN : ACCENT);
    }
}

/* Screens not built yet show their name, so the button can be tried. */
static void paint_placeholder(void *ctx) {
    const char *name = ctx;
    header(name);
    gfx_text(10, 80, "COMING IN A LATER MILESTONE", GREY, 1);
}

static void ui_task(void *arg) {
    static ui_radio_status_t snapshot;
    for (;;) {
        screen_t s = current;
        if (s == SCREEN_RADIO_TEST) {
            taskENTER_CRITICAL(&status_mux);
            snapshot = radio_status;
            taskEXIT_CRITICAL(&status_mux);
            display_frame(BG, paint_radio_test, &snapshot);
        } else {
            display_frame(BG, paint_placeholder, (void *)names[s]);
        }
        vTaskDelay(pdMS_TO_TICKS(REFRESH_MS));
    }
}

esp_err_t ui_start(void) {
    /* Low priority: the radio's timing matters more than the screen's. */
    return xTaskCreate(ui_task, "ui", 4096, NULL, 2, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
