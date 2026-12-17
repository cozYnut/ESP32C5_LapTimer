/* The BOOT button: each press flips to the next screen. GPL-3.0. */
#include "button.h"

#include "board.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define POLL_MS     10
#define STABLE_POLLS 3 /* 30 ms of the same level counts as a change */

static button_press_fn callback;

static void button_task(void *arg) {
    int stable = 1, last = 1, count = 0; /* 1 = released (pull-up) */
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
            if (stable == 0 && callback) callback(); /* pressed */
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

esp_err_t button_start(button_press_fn on_press) {
    callback = on_press;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BOARD_BUTTON_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    esp_err_t e = gpio_config(&io);
    if (e != ESP_OK) return e;
    return xTaskCreate(button_task, "button", 2048, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
