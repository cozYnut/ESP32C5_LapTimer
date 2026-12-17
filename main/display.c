/* ST7789 screen, drawn in horizontal strips to save RAM. GPL-3.0. */
#include "display.h"

#include <string.h>
#include "board.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "font.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "display";

/* Panel orientation for landscape. Unverified on the real board: if the
 * picture is mirrored, flip these. */
#define LANDSCAPE_SWAP_XY  true
#define LANDSCAPE_MIRROR_X true
#define LANDSCAPE_MIRROR_Y false
#define PANEL_INVERT       true

#define STRIP_H 20

static esp_lcd_panel_handle_t panel;
static SemaphoreHandle_t sent;
static uint16_t *strip; /* DISPLAY_W x STRIP_H, byte-swapped RGB565 */
static int strip_y0;

static bool on_sent(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx) {
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(sent, &woken);
    return woken == pdTRUE;
}

esp_err_t display_init(void) {
    gpio_config_t bl = {.pin_bit_mask = 1ULL << BOARD_LCD_PIN_BL, .mode = GPIO_MODE_OUTPUT};
    ESP_RETURN_ON_ERROR(gpio_config(&bl), TAG, "backlight pin");
    display_backlight(false);

    spi_bus_config_t bus = {
        .sclk_io_num = BOARD_LCD_PIN_CLK,
        .mosi_io_num = BOARD_LCD_PIN_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = DISPLAY_W * STRIP_H * 2,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(BOARD_LCD_SPI_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "spi bus");

    sent = xSemaphoreCreateBinary();
    if (!sent) return ESP_ERR_NO_MEM;
    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = BOARD_LCD_PIN_CS,
        .dc_gpio_num = BOARD_LCD_PIN_DC,
        .spi_mode = 0,
        .pclk_hz = BOARD_LCD_PIXEL_HZ,
        .trans_queue_depth = 4,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .on_color_trans_done = on_sent,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)BOARD_LCD_SPI_HOST, &io_cfg, &io),
                        TAG, "panel io");
    esp_lcd_panel_dev_config_t dev = {
        .reset_gpio_num = BOARD_LCD_PIN_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(io, &dev, &panel), TAG, "st7789");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(panel, PANEL_INVERT), TAG, "invert");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(panel, LANDSCAPE_SWAP_XY), TAG, "swap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(panel, LANDSCAPE_MIRROR_X, LANDSCAPE_MIRROR_Y), TAG, "mirror");
    /* In landscape the panel's 172-pixel side is the controller's row axis. */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(panel, 0, BOARD_LCD_COL_OFFSET), TAG, "gap");

    strip = heap_caps_malloc(DISPLAY_W * STRIP_H * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!strip) return ESP_ERR_NO_MEM;
    xSemaphoreGive(sent); /* nothing in flight yet */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "on");
    display_backlight(true);
    return ESP_OK;
}

void display_backlight(bool on) {
    gpio_set_level(BOARD_LCD_PIN_BL, on ? 1 : 0);
}

static inline uint16_t swap16(uint16_t c) {
    return (uint16_t)((c << 8) | (c >> 8));
}

void gfx_fill(int x, int y, int w, int h, uint16_t color) {
    int y1 = y + h, x1 = x + w;
    if (x < 0) x = 0;
    if (x1 > DISPLAY_W) x1 = DISPLAY_W;
    if (y < strip_y0) y = strip_y0;
    if (y1 > strip_y0 + STRIP_H) y1 = strip_y0 + STRIP_H;
    if (y1 > DISPLAY_H) y1 = DISPLAY_H;
    if (x >= x1 || y >= y1) return;
    uint16_t c = swap16(color);
    for (int row = y; row < y1; row++) {
        uint16_t *p = strip + (row - strip_y0) * DISPLAY_W + x;
        for (int col = x; col < x1; col++) *p++ = c;
    }
}

void gfx_hline(int x, int y, int w, uint16_t color) {
    gfx_fill(x, y, w, 1, color);
}

void gfx_vline(int x, int y, int h, uint16_t color) {
    gfx_fill(x, y, 1, h, color);
}

int gfx_text(int x, int y, const char *s, uint16_t color, int scale) {
    int adv = (FONT_W + 1) * scale;
    /* Skip text entirely outside this strip. */
    if (y >= strip_y0 + STRIP_H || y + FONT_H * scale <= strip_y0) return x + adv * (int)strlen(s);
    for (; *s; s++, x += adv) {
        int ch = (unsigned char)*s;
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        if (ch < FONT_FIRST || ch > FONT_LAST) ch = '?';
        const uint8_t *g = font5x7[ch - FONT_FIRST];
        for (int r = 0; r < FONT_H; r++)
            for (int c = 0; c < FONT_W; c++)
                if (g[r] & (0x10 >> c)) gfx_fill(x + c * scale, y + r * scale, scale, scale, color);
    }
    return x;
}

int gfx_text_width(const char *s, int scale) {
    int n = (int)strlen(s);
    return n ? n * (FONT_W + 1) * scale - scale : 0;
}

void display_frame(uint16_t bg, display_paint_fn paint, void *ctx) {
    for (int y = 0; y < DISPLAY_H; y += STRIP_H) {
        int h = DISPLAY_H - y < STRIP_H ? DISPLAY_H - y : STRIP_H;
        xSemaphoreTake(sent, portMAX_DELAY); /* previous strip is out */
        strip_y0 = y;
        gfx_fill(0, y, DISPLAY_W, h, bg);
        paint(ctx);
        esp_lcd_panel_draw_bitmap(panel, 0, y, DISPLAY_W, y + h, strip);
    }
}
