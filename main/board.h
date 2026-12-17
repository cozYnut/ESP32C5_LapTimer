/* Board: Waveshare ESP32-C5-LCD-1.47. GPL-3.0. */
#pragma once

/* ST7789, 172 x 320 panel, used in landscape (320 x 172). */
#define BOARD_LCD_SPI_HOST   SPI2_HOST
#define BOARD_LCD_PIN_CLK    7
#define BOARD_LCD_PIN_MOSI   6
#define BOARD_LCD_PIN_CS     23
#define BOARD_LCD_PIN_DC     24
#define BOARD_LCD_PIN_RST    26
#define BOARD_LCD_PIN_BL     10
#define BOARD_LCD_PIXEL_HZ   (40 * 1000 * 1000)
#define BOARD_LCD_NATIVE_W   172
#define BOARD_LCD_NATIVE_H   320
/* A 172-wide ST7789 panel sits at columns 34..205 of the controller's 240.
 * General knowledge for these panels, not yet checked on this board. */
#define BOARD_LCD_COL_OFFSET 34

/* BOOT button (active low). Believed to be GPIO28, the C5's boot strap pin;
 * not yet confirmed on this board's schematic. */
#define BOARD_BUTTON_PIN     28

/* WS2812 RGB LED (not used yet). */
#define BOARD_RGB_LED_PIN    8
