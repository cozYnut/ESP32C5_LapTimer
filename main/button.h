/* The BOOT button: each press flips to the next screen. GPL-3.0. */
#pragma once
#include "esp_err.h"

typedef void (*button_press_fn)(void);
/* Poll the button in its own task; call on_press once per debounced press. */
esp_err_t button_start(button_press_fn on_press);
