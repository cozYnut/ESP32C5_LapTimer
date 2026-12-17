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
#include "nvs_flash.h"
#include "radio.h"
#include "ui.h"

static const char *TAG = "main";

app_radio_test_t app_radio_test = {
    .mhz = 5800, /* F4 / R5 area; change with FREQ */
    .rate = RADIO_RATE_20M,
    .samples = 4096,
};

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

    if ((e = display_init()) != ESP_OK) ESP_LOGE(TAG, "display: %s", esp_err_to_name(e));
    ESP_ERROR_CHECK(ui_start());
    ESP_ERROR_CHECK(button_start(ui_next_screen));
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
    printf("ESP32C5_LapTimer ready. HELP lists commands.\n");
}
