/* Text commands over the USB serial port, for bench testing. GPL-3.0.
 *   HELP              list commands
 *   INFO              firmware, mode, slots, gain, tune timing, free memory
 *   GAIN <code>|AUTO  receive gain: fixed code (default 45) or the PHY's own
 *   FREQ <mhz>        tune the radio test (e.g. FREQ 5658)
 *   RATE <0-5>        80, 40, 20, 10, 8, 4 MS/s
 *   SAMPLES <n>       samples per capture (256..16380)
 *   RECAL             re-measure receive DC at the current frequency
 *   LEVEL             print the last measurement
 *   SCREEN <n>|NEXT   show a screen
 *   MODE TEST|NODE    single-channel radio test, or the lap timer
 *   SLOT <1-8> <mhz>|OFF            set a pilot's channel
 *   THRESH <1-8> <enter> <exit>     pass levels (RSSI 0-255)
 *   MINLAP <ms>       shortest lap counted
 *   SMOOTH <0-99>     RSSI smoothing
 *   RSSI              levels, peaks and the hop round time
 *   RACE START|STOP   count passes (start clears laps)
 *   FORGETDC          measure DC again at every channel
 *   PEAKS             start every slot's peak and nadir over
 *   LAPS ON|OFF       print each lap as it happens (off at boot)
 *   LOG ON|OFF        system log messages (off at boot)
 *   JSON              settings and live levels on one line, for the setup page
 *   SWEEP             the last band sweep, dBFS per MHz from 5645 MHz
 *   SIGNALS           what recognition found in recent sweeps
 *   DWELL <mhz> [ms]  bench test: capture timeline on one frequency (scanner
 *                     must be running: MODE SCAN or the spectrum screen)
 *   ATTEN <dB>        attenuator between VTX and timer (power meter)
 *   POWERREF <1-8> <dBm>   calibrate: a known power is on that slot's channel
 *   POWERFORGET       drop the power calibration
 *
 * The same USB port also carries the RotorHazard node protocol (rh.c), so
 * the timer stays silent unless asked, and LapRF packets (laprf.c), which
 * start with 'Z' (0x5A). A text command must start with a capital letter
 * other than Q or Z; RotorHazard's command bytes never do. */
#include "console.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "node.h"
#include "laprf.h"
#include "power.h"
#include "rh.h"
#include "scanner.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "ui.h"

extern void app_print_level(void);

volatile bool console_print_laps;

static void help(void) {
    printf("Commands: HELP INFO FREQ <mhz> RATE <0-5> SAMPLES <n> RECAL LEVEL SCREEN <n>|NEXT\n"
           "          MODE TEST|NODE SLOT <1-8> <mhz>|OFF THRESH <1-8> <enter> <exit> MINLAP <ms>\n"
           "          SMOOTH <0-99> RSSI RACE START|STOP FORGETDC LAPS ON|OFF LOG ON|OFF JSON PEAKS\n"
           "          MODE SCAN SWEEP SIGNALS DWELL <mhz> [ms] ATTEN <dB> POWERREF <1-8> <dBm> POWERFORGET\n"
           "          GAIN <code>|AUTO\n"
           "Type commands in capitals.\n");
}

static const char *mode_name(app_mode_t m) {
    return m == APP_MODE_TEST ? "TEST" : m == APP_MODE_SCAN ? "SCAN" : "NODE";
}

static void info(void) {
    node_cfg_t c;
    node_get_cfg(&c);
    printf("ESP32C5_LapTimer %s  mode %s  radio used by %s  screen %s\n", esp_app_get_description()->version, mode_name(app_get_mode()),
           mode_name(app_radio_user()), ui_screen_name(ui_screen()));
    printf("minlap %u ms  smooth %u\n", c.min_lap_ms, c.smoothing);
    for (unsigned j = 0; j < NODE_SLOTS; j++)
        printf("slot %u  %u MHz  enter %u  exit %u\n", j + 1, c.slot[j].mhz, c.slot[j].enter, c.slot[j].exit);
    printf("test freq %u MHz  rate %lu Hz  samples %u\n", app_radio_test.mhz,
           (unsigned long)radio_rate_hz(app_radio_test.rate), app_radio_test.samples);
    bool manual;
    unsigned code, max_code;
    radio_get_gain(&manual, &code, &max_code);
    uint32_t tunes, avg_us, max_us;
    radio_tune_stats(&tunes, &avg_us, &max_us);
    printf("gain %s %u (max %u)  tunes %lu avg %lu us worst %lu us\n", manual ? "manual" : "auto", code, max_code,
           (unsigned long)tunes, (unsigned long)avg_us, (unsigned long)max_us);
    printf("heap free %u  largest block %u  lowest ever %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
}

/* One line of JSON for web/setup.html. */
static void json(void) {
    node_cfg_t c;
    node_status_t st;
    node_get_cfg(&c);
    node_get_status(&st);
    power_cfg_t pc;
    power_get(&pc);
    printf("{\"mode\":\"%s\",\"link\":\"%s\",\"minlap\":%u,\"smooth\":%u,\"running\":%d,\"racing\":%d,"
           "\"round_us\":%lu,\"radio\":\"%s\",\"power_cal\":%d,\"atten\":%.1f,\"slots\":[",
           app_get_mode() == APP_MODE_TEST ? "TEST" : "NODE", laprf_active() ? "LAPRF" : "USB", c.min_lap_ms,
           c.smoothing, st.running, st.racing, (unsigned long)st.loop_us,
           app_radio_user() == APP_MODE_SCAN ? "SCAN" : app_radio_user() == APP_MODE_TEST ? "TEST" : "NODE", pc.calibrated,
           (double)pc.atten_db);
    for (unsigned j = 0; j < NODE_SLOTS; j++) {
        const node_slot_status_t *s = &st.slot[j];
        printf("%s{\"mhz\":%u,\"enter\":%u,\"exit\":%u,\"rssi\":%u,\"peak\":%u,\"nadir\":%u,\"cross\":%d,"
               "\"laps\":%u,\"last_ms\":%lu,\"dbm\":%.1f}",
               j ? "," : "", c.slot[j].mhz, c.slot[j].enter, c.slot[j].exit, s->rssi, s->peak, s->nadir, s->crossing,
               s->laps, (unsigned long)s->last_lap_ms, (double)power_dbm(s->rssi));
    }
    printf("]}\n");
}

/* PEAKS: start each slot's peak and nadir over (for calibrating). */
static void reset_peaks(void) {
    for (unsigned j = 0; j < NODE_SLOTS; j++) node_reset_peaks(j);
}

static void rssi(void) {
    node_status_t st;
    node_get_status(&st);
    uint32_t measures, restores;
    radio_dc_stats(&measures, &restores);
    printf("%s%s  round %lu us  dc measured %lu reused %lu\n", st.running ? "hopping" : "stopped",
           st.racing ? " racing" : "", (unsigned long)st.loop_us, (unsigned long)measures,
           (unsigned long)restores);
    for (unsigned j = 0; j < NODE_SLOTS; j++) {
        const node_slot_status_t *s = &st.slot[j];
        printf("slot %u  rssi %3u  peak %3u  nadir %3u  laps %u%s\n", j + 1, s->rssi, s->peak, s->nadir, s->laps,
               s->crossing ? "  CROSSING" : "");
    }
}

/* Slot argument 1-8 to index 0-7, or -1. */
static int slot_arg(const char *a) {
    int n = a ? atoi(a) : 0;
    return n >= 1 && n <= NODE_SLOTS ? n - 1 : -1;
}

static void set_cfg(const node_cfg_t *c) {
    esp_err_t e = node_set_cfg(c);
    printf(e == ESP_OK ? "OK\n" : "ERR %s\n", esp_err_to_name(e));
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
    } else if (!strcmp(cmd, "MODE") && arg) {
        if (!strcmp(arg, "TEST")) app_set_mode(APP_MODE_TEST);
        else if (!strcmp(arg, "NODE")) app_set_mode(APP_MODE_NODE);
        else if (!strcmp(arg, "SCAN")) app_set_mode(APP_MODE_SCAN);
        else return (void)printf("ERR TEST, NODE or SCAN\n");
        printf("OK\n");
    } else if (!strcmp(cmd, "SLOT") && arg) {
        int j = slot_arg(arg);
        char *v = strtok(NULL, " \t");
        if (j < 0 || !v) return (void)printf("ERR SLOT <1-8> <mhz>|OFF\n");
        node_cfg_t c;
        node_get_cfg(&c);
        c.slot[j].mhz = strcmp(v, "OFF") ? (uint16_t)strtoul(v, NULL, 10) : 0;
        set_cfg(&c);
    } else if (!strcmp(cmd, "THRESH") && arg) {
        int j = slot_arg(arg);
        char *en = strtok(NULL, " \t"), *ex = strtok(NULL, " \t");
        if (j < 0 || !en || !ex) return (void)printf("ERR THRESH <1-8> <enter> <exit>\n");
        node_cfg_t c;
        node_get_cfg(&c);
        unsigned enter = strtoul(en, NULL, 10), exit = strtoul(ex, NULL, 10);
        if (enter > 255 || exit > enter) return (void)printf("ERR need exit <= enter <= 255\n");
        c.slot[j].enter = enter;
        c.slot[j].exit = exit;
        set_cfg(&c);
    } else if (!strcmp(cmd, "MINLAP") && arg) {
        node_cfg_t c;
        node_get_cfg(&c);
        unsigned ms = strtoul(arg, NULL, 10);
        if (ms > 60000) return (void)printf("ERR 0-60000\n");
        c.min_lap_ms = ms;
        set_cfg(&c);
    } else if (!strcmp(cmd, "SMOOTH") && arg) {
        node_cfg_t c;
        node_get_cfg(&c);
        unsigned v = strtoul(arg, NULL, 10);
        if (v > 99) return (void)printf("ERR 0-99\n");
        c.smoothing = v;
        set_cfg(&c);
    } else if (!strcmp(cmd, "RSSI")) {
        rssi();
    } else if (!strcmp(cmd, "RACE") && arg) {
        if (!strcmp(arg, "START")) node_race_start();
        else if (!strcmp(arg, "STOP")) node_race_stop();
        else return (void)printf("ERR START or STOP\n");
        printf("OK\n");
    } else if (!strcmp(cmd, "GAIN") && arg) {
        if (!strcmp(arg, "AUTO")) radio_set_gain(false, 45);
        else radio_set_gain(true, (unsigned)strtoul(arg, NULL, 10));
        printf("OK\n");
    } else if (!strcmp(cmd, "FORGETDC")) {
        radio_forget_dc();
        printf("OK\n");
    } else if (!strcmp(cmd, "SWEEP")) {
        static float sw[SCAN_POINTS];
        uint32_t n;
        if (!scanner_get_sweep(sw, &n)) return (void)printf("ERR no sweep yet (MODE SCAN)\n");
        printf("SWEEP %u %lu", SCAN_START_MHZ, (unsigned long)n);
        for (unsigned k = 0; k < SCAN_POINTS; k++) printf(" %.1f", (double)sw[k]);
        printf("\n");
    } else if (!strcmp(cmd, "SIGNALS")) {
        recog_result_t r[RECOG_MAX];
        unsigned n = scanner_get_signals(r, RECOG_MAX);
        char label[24];
        for (unsigned i = 0; i < n; i++) {
            recog_label(&r[i], label, sizeof(label));
            printf("SIGNAL %u-%u MHz peak %.1f dBFS spread %.1f dB  on %.0f%% frame %.2f ms  -> %s\n", r[i].block.lo_mhz,
                   r[i].block.hi_mhz, (double)r[i].block.peak_dbfs, (double)r[i].block.top_spread_db,
                   (double)(r[i].dwell.duty * 100), (double)r[i].dwell.frame_ms, label);
        }
        printf("OK %u\n", n);
    } else if (!strcmp(cmd, "DWELL") && arg) {
        char *v = strtok(NULL, " \t");
        unsigned mhz = strtoul(arg, NULL, 10), ms = v ? strtoul(v, NULL, 10) : 300;
        if (mhz < 5000 || mhz > 6000 || ms < 10 || ms > 2000) return (void)printf("ERR DWELL <5000-6000> [10-2000 ms]\n");
        if (!scanner_running()) return (void)printf("ERR scanner not running (MODE SCAN)\n");
        scanner_request_dwell(mhz, ms);
    } else if (!strcmp(cmd, "ATTEN") && arg) {
        esp_err_t e = power_set_atten(strtof(arg, NULL));
        printf(e == ESP_OK ? "OK\n" : "ERR %s\n", esp_err_to_name(e));
    } else if (!strcmp(cmd, "POWERREF") && arg) {
        int j = slot_arg(arg);
        char *v = strtok(NULL, " \t");
        if (j < 0 || !v) return (void)printf("ERR POWERREF <1-8> <dBm>\n");
        esp_err_t e = power_reference(j, strtof(v, NULL));
        printf(e == ESP_OK ? "OK\n" : "ERR %s (signal too weak or too strong?)\n", esp_err_to_name(e));
    } else if (!strcmp(cmd, "POWERFORGET")) {
        esp_err_t e = power_forget();
        printf(e == ESP_OK ? "OK\n" : "ERR %s\n", esp_err_to_name(e));
    } else if (!strcmp(cmd, "JSON")) {
        json();
    } else if (!strcmp(cmd, "PEAKS")) {
        reset_peaks();
        printf("OK\n");
    } else if (!strcmp(cmd, "LAPS") && arg) {
        console_print_laps = !strcmp(arg, "ON");
        printf("OK\n");
    } else if (!strcmp(cmd, "LOG") && arg) {
        esp_log_level_set("*", strcmp(arg, "ON") ? ESP_LOG_NONE : ESP_LOG_INFO);
        printf("OK\n");
    } else {
        printf("ERR command (HELP lists them)\n");
    }
}

static SemaphoreHandle_t out_lock;

/* Replies and records come from several tasks; one at a time on the port. */
static void host_write(const uint8_t *data, unsigned n) {
    xSemaphoreTake(out_lock, portMAX_DELAY);
    fwrite(data, 1, n, stdout);
    fflush(stdout);
    xSemaphoreGive(out_lock);
}

/* A text line that stops arriving is dropped, so a stray byte can't hold
 * back RotorHazard's commands. */
#define LINE_TIMEOUT_MS 500

static bool text_start(uint8_t b) {
    return b >= 'A' && b <= 'Y' && b != 'Q'; /* Q: RotorHazard, Z: LapRF */
}

static void console_task(void *arg) {
    char line[64];
    size_t len = 0;
    bool in_line = false;
    uint32_t line_ms = 0;
    uint8_t buf[64];
    for (;;) {
        int n = usb_serial_jtag_read_bytes(buf, sizeof(buf), pdMS_TO_TICKS(20));
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        rh_poll(now);
        if (in_line && now - line_ms > LINE_TIMEOUT_MS) in_line = false;
        for (int k = 0; k < n; k++) {
            uint8_t b = buf[k];
            if (rh_busy()) {
                rh_byte(b, now);
            } else if (laprf_in_packet() || (!in_line && b == LAPRF_SOR)) {
                laprf_byte(b);
            } else if (in_line) {
                if (b == '\r' || b == '\n') {
                    line[len] = 0;
                    in_line = false;
                    handle(line);
                } else if (len < sizeof(line) - 1) {
                    line[len++] = (char)b;
                }
                line_ms = now;
            } else if (text_start(b)) {
                in_line = true;
                len = 0;
                line[len++] = (char)b;
                line_ms = now;
            } else if (b != '\r' && b != '\n' && b != ' ') {
                laprf_stop(); /* RotorHazard is talking now */
                rh_byte(b, now);
            }
        }
    }
}

esp_err_t console_start(void) {
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    esp_err_t e = usb_serial_jtag_driver_install(&cfg);
    if (e != ESP_OK) return e;
    usb_serial_jtag_vfs_use_driver(); /* stdout through the driver; input is read from it directly */
    out_lock = xSemaphoreCreateMutex();
    if (!out_lock) return ESP_ERR_NO_MEM;
    rh_init(host_write);
    laprf_init(host_write);
    return xTaskCreate(console_task, "console", 4096, NULL, 7, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
