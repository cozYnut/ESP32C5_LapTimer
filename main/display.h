/* ST7789 screen, drawn in horizontal strips to save RAM. GPL-3.0.
 *
 * A frame is painted by a callback that is run once per strip: the drawing
 * functions below clip to the current strip, so the callback just draws the
 * whole screen every time. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define DISPLAY_W 320
#define DISPLAY_H 172

/* RGB565 colour from 8-bit components. */
#define RGB(r, g, b) ((uint16_t)((((r) & 0xf8) << 8) | (((g) & 0xfc) << 3) | ((b) >> 3)))

esp_err_t display_init(void);
void display_backlight(bool on);

typedef void (*display_paint_fn)(void *ctx);
/* Paint a whole frame over bg, strip by strip, and send it to the panel. */
void display_frame(uint16_t bg, display_paint_fn paint, void *ctx);

/* Drawing, for use inside a paint callback. */
void gfx_fill(int x, int y, int w, int h, uint16_t color);
void gfx_hline(int x, int y, int w, uint16_t color);
void gfx_vline(int x, int y, int h, uint16_t color);
/* Text in the 5x7 font, each pixel scale x scale; returns the x after it. */
int gfx_text(int x, int y, const char *s, uint16_t color, int scale);
int gfx_text_width(const char *s, int scale);
