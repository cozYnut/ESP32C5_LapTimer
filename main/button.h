/* The BOOT button. GPL-3.0.
 * A press flips to the next screen. On screens that ask for it (the race
 * screen), two presses close together are a double press instead. */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

typedef void (*button_press_fn)(void);
typedef bool (*button_wants_double_fn)(void);

/* Poll the button in its own task. on_press runs once per press. When
 * wants_double (may be NULL) says so at the first press, a second press
 * within BUTTON_DOUBLE_MS runs on_double instead, and a lone press runs
 * on_press once that time has passed. */
#define BUTTON_DOUBLE_MS 400
esp_err_t button_start(button_press_fn on_press, button_press_fn on_double, button_wants_double_fn wants_double);
