/* The BOOT button. GPL-3.0. See button.h. */
#include "button.h"

#include "board.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define POLL_MS      10
#define STABLE_POLLS 5 /* 50 ms of the same level counts as a change */

static button_press_fn single_cb, double_cb;
static button_wants_double_fn wants_double_cb;

static uint32_t now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void button_task(void *arg) {
    int stable = 1, last = 1, count = 0; /* 1 = released (pull-up) */
    bool pending = false;                /* a first press waits for a second */
    uint32_t pending_ms = 0;
    for (;;) {
        int level = gpio_get_level(BOARD_BUTTON_PIN);
        if (level == last) {
            if (count < STABLE_POLLS) count++;
        } else {
            count = 0;
            last = level;
        }
        if (count == STABLE_POLLS && level != stable) {
            stable = level;
            if (stable == 0) { /* pressed */
                if (pending) {
                    pending = false;
                    if (double_cb) double_cb();
                } else if (double_cb && wants_double_cb && wants_double_cb()) {
                    pending = true;
                    pending_ms = now_ms();
                } else if (single_cb) {
                    single_cb();
                }
            }
        }
        if (pending && now_ms() - pending_ms > BUTTON_DOUBLE_MS) {
            pending = false;
            if (single_cb) single_cb();
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

esp_err_t button_start(button_press_fn on_press, button_press_fn on_double, button_wants_double_fn wants_double) {
    single_cb = on_press;
    double_cb = on_double;
    wants_double_cb = wants_double;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BOARD_BUTTON_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    esp_err_t e = gpio_config(&io);
    if (e != ESP_OK) return e;
    return xTaskCreate(button_task, "button", 2048, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
