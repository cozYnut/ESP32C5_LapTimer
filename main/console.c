/* Text commands over the USB serial port, for bench testing. GPL-3.0.
 *   HELP              list commands
 *   INFO              firmware, frequency, rate, screen
 *   FREQ <mhz>        tune the radio test (e.g. FREQ 5658)
 *   RATE <0-5>        80, 40, 20, 10, 8, 4 MS/s
 *   SAMPLES <n>       samples per capture (256..16380)
 *   RECAL             re-measure receive DC at the current frequency
 *   LEVEL             print the last measurement
 *   SCREEN <n>|NEXT   show a screen */
#include "console.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ui.h"

extern void app_print_level(void);

static void help(void) {
    printf("Commands: HELP INFO FREQ <mhz> RATE <0-5> SAMPLES <n> RECAL LEVEL SCREEN <n>|NEXT\n");
}

static void info(void) {
    printf("ESP32C5_LapTimer m1  freq %u MHz  rate %lu Hz  samples %u  screen %s\n", app_radio_test.mhz,
           (unsigned long)radio_rate_hz(app_radio_test.rate), app_radio_test.samples,
           ui_screen_name(ui_screen()));
}

static void handle(char *line) {
    for (char *p = line; *p; p++) *p = (char)toupper((unsigned char)*p);
    char *cmd = strtok(line, " \t");
    char *arg = strtok(NULL, " \t");
    if (!cmd) return;
    if (!strcmp(cmd, "HELP")) {
        help();
    } else if (!strcmp(cmd, "INFO")) {
        info();
    } else if (!strcmp(cmd, "FREQ") && arg) {
        unsigned mhz = (unsigned)strtoul(arg, NULL, 10);
        if (mhz >= 2300 && mhz <= 6000) {
            app_radio_test.mhz = mhz;
            printf("OK\n");
        } else {
            printf("ERR range 2300-6000\n");
        }
    } else if (!strcmp(cmd, "RATE") && arg) {
        unsigned r = (unsigned)strtoul(arg, NULL, 10);
        if (r <= RADIO_RATE_4M) {
            app_radio_test.rate = (radio_rate_t)r;
            printf("OK\n");
        } else {
            printf("ERR rate 0-5\n");
        }
    } else if (!strcmp(cmd, "SAMPLES") && arg) {
        unsigned n = (unsigned)strtoul(arg, NULL, 10);
        if (n >= 256 && n <= RADIO_MAX_SAMPLES) {
            app_radio_test.samples = n;
            printf("OK\n");
        } else {
            printf("ERR samples 256-%u\n", RADIO_MAX_SAMPLES);
        }
    } else if (!strcmp(cmd, "RECAL")) {
        app_radio_test.recal = true;
        printf("OK\n");
    } else if (!strcmp(cmd, "LEVEL")) {
        app_print_level();
    } else if (!strcmp(cmd, "SCREEN") && arg) {
        if (!strcmp(arg, "NEXT"))
            ui_next_screen();
        else
            ui_set_screen((screen_t)strtoul(arg, NULL, 10));
        printf("OK %s\n", ui_screen_name(ui_screen()));
    } else {
        printf("ERR command (HELP lists them)\n");
    }
}

static void console_task(void *arg) {
    char line[64];
    size_t len = 0;
    for (;;) {
        int c = getchar();
        if (c == EOF) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (c == '\r' || c == '\n') {
            line[len] = 0;
            if (len) handle(line);
            len = 0;
        } else if (len < sizeof(line) - 1) {
            line[len++] = (char)c;
        }
    }
}

esp_err_t console_start(void) {
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    esp_err_t e = usb_serial_jtag_driver_install(&cfg);
    if (e != ESP_OK) return e;
    usb_serial_jtag_vfs_use_driver(); /* blocking stdin/stdout through the driver */
    setvbuf(stdin, NULL, _IONBF, 0);
    return xTaskCreate(console_task, "console", 4096, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
