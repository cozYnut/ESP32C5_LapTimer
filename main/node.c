/* Hopping, RSSI and pass detection. GPL-3.0. See node.h. */
#include "node.h"

#include <string.h>
#include "dsp.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "radio.h"

static const char *TAG = "node";

/* Each hop: tune, then a short capture. 1024 samples at 20 MS/s is 51 us of
 * signal covering +-10 MHz around the channel, wide enough for an analog
 * video carrier and narrow enough to miss the next race channel. */
#define HOP_SAMPLES 1024
#define HOP_RATE RADIO_RATE_20M

#define CFG_VERSION 1
static const uint16_t raceband[NODE_SLOTS] = {5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917};

static node_cfg_t cfg;
static node_status_t status;
static float level[NODE_SLOTS];     /* smoothed RSSI, unrounded */
static int64_t peak_time[NODE_SLOTS];
static uint8_t cross_peak[NODE_SLOTS];
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t laps;
static volatile bool want_running;

static void defaults(node_cfg_t *c) {
    memset(c, 0, sizeof(*c));
    for (unsigned j = 0; j < NODE_SLOTS; j++) {
        c->slot[j].mhz = raceband[j];
        c->slot[j].enter = 150;
        c->slot[j].exit = 130;
    }
    c->min_lap_ms = 3000;
    c->smoothing = 60;
}

static void load(void) {
    defaults(&cfg);
    nvs_handle_t h;
    if (nvs_open("node", NVS_READONLY, &h) != ESP_OK) return;
    uint8_t ver = 0;
    node_cfg_t saved;
    size_t len = sizeof(saved);
    if (nvs_get_u8(h, "ver", &ver) == ESP_OK && ver == CFG_VERSION &&
        nvs_get_blob(h, "cfg", &saved, &len) == ESP_OK && len == sizeof(saved))
        cfg = saved;
    nvs_close(h);
}

static esp_err_t save(const node_cfg_t *c) {
    nvs_handle_t h;
    esp_err_t e = nvs_open("node", NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    e = nvs_set_u8(h, "ver", CFG_VERSION);
    if (e == ESP_OK) e = nvs_set_blob(h, "cfg", c, sizeof(*c));
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

void node_get_cfg(node_cfg_t *c) {
    taskENTER_CRITICAL(&mux);
    *c = cfg;
    taskEXIT_CRITICAL(&mux);
}

esp_err_t node_set_cfg(const node_cfg_t *c) {
    node_cfg_t v = *c;
    if (v.smoothing > 99) v.smoothing = 99;
    for (unsigned j = 0; j < NODE_SLOTS; j++) {
        if (v.slot[j].mhz && (v.slot[j].mhz < 5000 || v.slot[j].mhz > 6000)) return ESP_ERR_INVALID_ARG;
        if (v.slot[j].exit > v.slot[j].enter) return ESP_ERR_INVALID_ARG;
    }
    taskENTER_CRITICAL(&mux);
    cfg = v;
    taskEXIT_CRITICAL(&mux);
    return save(&v);
}

void node_race_start(void) {
    xQueueReset(laps);
    taskENTER_CRITICAL(&mux);
    status.racing = true;
    status.race_start_us = esp_timer_get_time();
    for (unsigned j = 0; j < NODE_SLOTS; j++) {
        node_slot_status_t *s = &status.slot[j];
        s->laps = 0;
        s->last_pass_us = 0;
        s->peak = s->nadir = s->rssi;
        s->crossing = false;
    }
    taskEXIT_CRITICAL(&mux);
}

void node_race_stop(void) {
    taskENTER_CRITICAL(&mux);
    status.racing = false;
    taskEXIT_CRITICAL(&mux);
}

void node_get_status(node_status_t *st) {
    taskENTER_CRITICAL(&mux);
    *st = status;
    taskEXIT_CRITICAL(&mux);
}

bool node_next_lap(node_lap_t *lap, uint32_t timeout_ms) {
    return laps && xQueueReceive(laps, lap, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void node_set_running(bool run) {
    want_running = run;
}

/* One new reading for slot j, taken at time now. */
static void update(unsigned j, float dbfs, int64_t now, const node_cfg_t *c) {
    float raw = (float)node_rssi_from_dbfs(dbfs);
    float a = c->smoothing / 100.0f;
    level[j] = a * level[j] + (1.0f - a) * raw;
    uint8_t r = (uint8_t)(level[j] + 0.5f);
    node_lap_t lap;
    bool counted = false;

    taskENTER_CRITICAL(&mux);
    node_slot_status_t *s = &status.slot[j];
    s->rssi = r;
    if (r > s->peak) s->peak = r;
    if (r < s->nadir) s->nadir = r;
    if (!s->crossing) {
        if (r >= c->slot[j].enter) {
            s->crossing = true;
            cross_peak[j] = r;
            peak_time[j] = now;
        }
    } else {
        if (r > cross_peak[j]) {
            cross_peak[j] = r;
            peak_time[j] = now;
        }
        if (r < c->slot[j].exit) {
            s->crossing = false;
            int64_t t = peak_time[j] - status.race_start_us;
            bool too_soon = s->laps && t - s->last_pass_us < (int64_t)c->min_lap_ms * 1000;
            if (status.racing && t >= 0 && !too_soon) {
                lap = (node_lap_t){.slot = j, .lap = s->laps, .time_us = t, .peak = cross_peak[j]};
                s->laps++;
                s->last_pass_us = t;
                counted = true;
            }
        }
    }
    taskEXIT_CRITICAL(&mux);
    if (counted && xQueueSend(laps, &lap, 0) != pdTRUE) ESP_LOGW(TAG, "lap queue full, lap lost");
}

static void hop_task(void *arg) {
    for (;;) {
        if (!want_running) {
            taskENTER_CRITICAL(&mux);
            status.running = false;
            taskEXIT_CRITICAL(&mux);
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        node_cfg_t c;
        node_get_cfg(&c);
        int64_t round_start = esp_timer_get_time();
        unsigned enabled = 0;
        for (unsigned j = 0; j < NODE_SLOTS; j++) {
            if (!c.slot[j].mhz) continue;
            enabled++;
            if (radio_tune(c.slot[j].mhz, false) != ESP_OK) continue;
            const uint32_t *words;
            int64_t t = esp_timer_get_time();
            if (radio_capture(HOP_SAMPLES, HOP_RATE, &words, NULL) != ESP_OK) continue;
            update(j, dsp_power_dbfs(words, HOP_SAMPLES), t, &c);
        }
        taskENTER_CRITICAL(&mux);
        status.running = true;
        status.loop_us = (uint32_t)(esp_timer_get_time() - round_start);
        taskEXIT_CRITICAL(&mux);
        /* Let lower tasks (screen, USB) run between rounds. */
        if (!enabled) vTaskDelay(pdMS_TO_TICKS(50));
        else vTaskDelay(1);
    }
}

esp_err_t node_start(void) {
    load();
    laps = xQueueCreate(32, sizeof(node_lap_t));
    if (!laps) return ESP_ERR_NO_MEM;
    return xTaskCreate(hop_task, "node_hop", 4096, NULL, 6, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
