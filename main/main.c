/* ESP32C5_LapTimer: start-up and the milestone 2 radio test. GPL-3.0. */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "app.h"
#include "button.h"
#include "console.h"
#include "display.h"
#include "dsp.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/uart_ll.h"
#include "laprf.h"
#include "node.h"
#include "nvs_flash.h"
#include "radio.h"
#include "rh.h"
#include "scanner.h"
#include "power.h"
#include "esp_timer.h"
#include "ui.h"

static const char *TAG = "main";

app_radio_test_t app_radio_test = {
    .mhz = 5800, /* F4 / R5 area; change with FREQ */
    .rate = RADIO_RATE_20M,
    .samples = 4096,
};

static volatile app_mode_t mode = APP_MODE_NODE;

app_mode_t app_get_mode(void) {
    return mode;
}

static volatile app_mode_t radio_user = APP_MODE_NODE;

void app_set_mode(app_mode_t m) {
    mode = m;
}

app_mode_t app_radio_user(void) {
    return radio_user;
}

/* Who gets the radio, re-decided 10 times a second. */
/* A timing host (FPVTrackside over LapRF, or RotorHazard) is talking. */
static bool host_active(void) {
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000), rh = rh_last_command_ms();
    return laprf_active() || (rh && now - rh < 3000);
}

/* BOOT double press on the race screen: start or stop a race, when no host
 * runs the race (with one, the host starts and stops it). */
static bool button_wants_double(void) {
    return ui_screen() == SCREEN_RACE && mode == APP_MODE_NODE && !host_active();
}

static void button_double(void) {
    if (!button_wants_double()) return;
    node_status_t st;
    node_get_status(&st);
    if (st.racing) node_race_stop();
    else node_race_start();
}

static void radio_owner_task(void *arg) {
    for (;;) {
        app_mode_t user = mode;
        if (user == APP_MODE_NODE && ui_screen() == SCREEN_SPECTRUM) {
            node_status_t st;
            node_get_status(&st);
            if (!st.racing && !host_active()) user = APP_MODE_SCAN;
        }
        radio_user = user;
        node_set_running(user == APP_MODE_NODE);
        scanner_set_running(user == APP_MODE_SCAN);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

#define TEST_FFT 256
static float spectrum[TEST_FFT];
static ui_radio_status_t status;
static portMUX_TYPE status_mux = portMUX_INITIALIZER_UNLOCKED;

void app_print_level(void) {
    ui_radio_status_t s;
    taskENTER_CRITICAL(&status_mux);
    s = status;
    taskEXIT_CRITICAL(&status_mux);
    if (!s.ok) {
        printf("ERR %s\n", s.error);
        return;
    }
    printf("LEVEL %u MHz  channel %.1f dBFS  all %.1f dBFS  capture %u us  #%lu\n", s.mhz,
           (double)s.channel_dbfs, (double)s.total_dbfs, (unsigned)s.capture_us, (unsigned long)s.captures);
}

static void publish(void) {
    ui_set_radio_status(&status);
}

/* Capture, measure and publish, about 10 times a second. */
static void radio_test_task(void *arg) {
    unsigned tuned = 0;
    for (;;) {
        if (radio_user != APP_MODE_TEST) {
            tuned = 0; /* the lap timer moves the radio */
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        unsigned mhz = app_radio_test.mhz;
        if (mhz != tuned || app_radio_test.recal) {
            esp_err_t e = radio_tune(mhz, app_radio_test.recal);
            app_radio_test.recal = false;
            if (e != ESP_OK) {
                taskENTER_CRITICAL(&status_mux);
                status.ok = false;
                snprintf(status.error, sizeof(status.error), "TUNE %s", esp_err_to_name(e));
                taskEXIT_CRITICAL(&status_mux);
                publish();
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
            tuned = mhz;
        }
        radio_rate_t rate = app_radio_test.rate;
        const uint32_t *words;
        uint32_t us;
        esp_err_t e = radio_capture(app_radio_test.samples, rate, &words, &us);
        ui_radio_status_t s = status;
        if (e != ESP_OK) {
            s.ok = false;
            snprintf(s.error, sizeof(s.error), "CAPTURE %s", esp_err_to_name(e));
        } else {
            unsigned n = app_radio_test.samples;
            s.ok = true;
            s.error[0] = 0;
            s.mhz = mhz;
            s.rate_hz = radio_rate_hz(rate);
            s.capture_us = us;
            s.captures++;
            s.total_dbfs = dsp_power_dbfs(words, n);
            dsp_spectrum(words, n, TEST_FFT, spectrum);
            s.channel_dbfs = dsp_band_dbfs(spectrum, TEST_FFT, s.rate_hz, 0, 5000000);
            /* Fold the FFT into the screen's bars (bin power summed). */
            const unsigned per = TEST_FFT / UI_SPECTRUM_BARS;
            for (unsigned b = 0; b < UI_SPECTRUM_BARS; b++) {
                float sum = 0;
                for (unsigned k = 0; k < per; k++) sum += powf(10.0f, spectrum[b * per + k] / 10.0f);
                s.bars[b] = 10.0f * log10f(sum + 1e-20f);
            }
        }
        taskENTER_CRITICAL(&status_mux);
        status = s;
        taskEXIT_CRITICAL(&status_mux);
        publish();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

/* Each lap goes to FPVTrackside in LapRF mode, and to the console when LAPS
 * ON asks for it (the port must otherwise stay quiet for RotorHazard). */
extern volatile bool console_print_laps;

static void lap_print_task(void *arg) {
    node_lap_t lap;
    for (;;) {
        if (!node_next_lap(&lap, 1000)) continue;
        laprf_send_lap(&lap); /* in LapRF mode only */
        if (console_print_laps && !laprf_active())
            printf("LAP slot %u lap %u time %lld ms peak %u\n", lap.slot + 1, lap.lap,
                   (long long)(lap.time_us / 1000), lap.peak);
    }
}

void app_main(void) {
    /* C5 rev 1.0: make sure UART0's clocks are on, so a USB reset can't leave
     * the ROM stuck with USB dead (seen when UART0 isn't the console). */
    uart_ll_enable_bus_clock(UART_NUM_0, true);
    uart_ll_sclk_enable(&UART0);

    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        e = nvs_flash_init();
    }
    ESP_ERROR_CHECK(e);

    power_init();
    if ((e = display_init()) != ESP_OK) ESP_LOGE(TAG, "display: %s", esp_err_to_name(e));
    ESP_ERROR_CHECK(ui_start());
    ESP_ERROR_CHECK(button_start(ui_next_screen, button_double, button_wants_double));
    ESP_ERROR_CHECK(console_start());

    e = radio_init();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "radio: %s", esp_err_to_name(e));
        status.ok = false;
        snprintf(status.error, sizeof(status.error), "RADIO %s", esp_err_to_name(e));
        publish();
        return;
    }
    /* Above the UI: the radio's timing matters most. */
    xTaskCreate(radio_test_task, "radio_test", 6144, NULL, 5, NULL);
    if ((e = node_start()) != ESP_OK) ESP_LOGE(TAG, "node: %s", esp_err_to_name(e));
    if ((e = scanner_start()) != ESP_OK) ESP_LOGE(TAG, "scanner: %s", esp_err_to_name(e));
    app_set_mode(APP_MODE_NODE);
    xTaskCreate(radio_owner_task, "radio_owner", 3072, NULL, 4, NULL);
    xTaskCreate(lap_print_task, "laps", 3072, NULL, 7, NULL);
    /* From here on the USB port speaks only when asked (RotorHazard expects
     * that of a node); LOG ON brings the log back. */
    esp_log_level_set("*", ESP_LOG_NONE);
}
