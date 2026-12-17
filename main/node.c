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

/* A turning point must stand this far (RSSI units) above or below the level
 * that follows it before it is recorded. */
#define EXT_HYSTERESIS 3
#define EXT_QUEUE 8

typedef struct {
    bool looking_for_peak;
    uint8_t level;
    uint32_t first_ms, last_ms;
    node_extremum_t queue[EXT_QUEUE];
    uint8_t head, count;
} ext_track_t;

static node_cfg_t cfg;
static ext_track_t ext[NODE_SLOTS];
static uint32_t cross_first_ms[NODE_SLOTS], cross_last_ms[NODE_SLOTS];
static node_status_t status;
static float level[NODE_SLOTS];     /* smoothed RSSI, unrounded */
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
        s->last_lap_ms = 0;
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

static uint32_t ms_of(int64_t us) {
    return (uint32_t)(us / 1000);
}

static void ext_push(ext_track_t *x, bool peak, uint32_t first, uint32_t last) {
    node_extremum_t e = {.peak = peak, .level = x->level, .first_ms = first,
                         .duration_ms = last - first > 65535 ? 65535 : (uint16_t)(last - first)};
    if (x->count == EXT_QUEUE) { /* full: drop the oldest */
        x->head = (x->head + 1) % EXT_QUEUE;
        x->count--;
    }
    x->queue[(x->head + x->count) % EXT_QUEUE] = e;
    x->count++;
}

/* Follow the level, recording each peak and nadir once the level has moved
 * EXT_HYSTERESIS away from it. */
static void ext_feed(ext_track_t *x, uint8_t r, uint32_t t) {
    if (x->looking_for_peak) {
        if (r > x->level) {
            x->level = r;
            x->first_ms = x->last_ms = t;
        } else if (r == x->level) {
            x->last_ms = t;
        } else if (r + EXT_HYSTERESIS <= x->level) {
            ext_push(x, true, x->first_ms, x->last_ms);
            x->looking_for_peak = false;
            x->level = r;
            x->first_ms = x->last_ms = t;
        }
    } else {
        if (r < x->level) {
            x->level = r;
            x->first_ms = x->last_ms = t;
        } else if (r == x->level) {
            x->last_ms = t;
        } else if (r >= x->level + EXT_HYSTERESIS) {
            ext_push(x, false, x->first_ms, x->last_ms);
            x->looking_for_peak = true;
            x->level = r;
            x->first_ms = x->last_ms = t;
        }
    }
}

/* One new reading for slot j, taken at time now (us since boot). Called with
 * the lock not held. */
static void update(unsigned j, float dbfs, int64_t now, const node_cfg_t *c) {
    float raw = (float)node_rssi_from_dbfs(dbfs);
    float a = c->smoothing / 100.0f;
    level[j] = a * level[j] + (1.0f - a) * raw;
    uint8_t r = (uint8_t)(level[j] + 0.5f);
    uint32_t t = ms_of(now);
    node_lap_t lap;
    bool counted = false;

    taskENTER_CRITICAL(&mux);
    node_slot_status_t *s = &status.slot[j];
    s->rssi = r;
    if (r > s->peak) s->peak = r;
    if (r < s->nadir) s->nadir = r;
    if (r < s->pass_nadir) s->pass_nadir = r;
    ext_feed(&ext[j], r, t);
    if (!s->crossing) {
        if (r >= c->slot[j].enter) {
            s->crossing = true;
            cross_peak[j] = r;
            cross_first_ms[j] = cross_last_ms[j] = t;
        }
    } else {
        if (r > cross_peak[j]) {
            cross_peak[j] = r;
            cross_first_ms[j] = cross_last_ms[j] = t;
        } else if (r == cross_peak[j]) {
            cross_last_ms[j] = t;
        }
        if (r < c->slot[j].exit) {
            /* The pass is the middle of the highest stretch of the crossing. */
            uint32_t pass = cross_first_ms[j] + (cross_last_ms[j] - cross_first_ms[j]) / 2;
            s->crossing = false;
            s->pass_gap_ms = s->passes ? pass - s->pass_ms : 0;
            s->passes++;
            s->pass_ms = pass;
            s->pass_peak = cross_peak[j];
            s->pass_nadir = r;
            int64_t since_start = (int64_t)pass * 1000 - status.race_start_us;
            bool too_soon = s->laps && since_start - s->last_pass_us < (int64_t)c->min_lap_ms * 1000;
            if (status.racing && since_start >= 0 && !too_soon) {
                lap = (node_lap_t){.slot = j, .lap = s->laps, .time_us = since_start, .peak = cross_peak[j]};
                if (s->laps) s->last_lap_ms = (uint32_t)((since_start - s->last_pass_us) / 1000);
                s->laps++;
                s->last_pass_us = since_start;
                counted = true;
            }
        }
    }
    taskEXIT_CRITICAL(&mux);
    if (counted && xQueueSend(laps, &lap, 0) != pdTRUE) ESP_LOGW(TAG, "lap queue full, lap lost");
}

static void reset_slot_locked(unsigned j) {
    node_slot_status_t *s = &status.slot[j];
    memset(s, 0, sizeof(*s));
    s->nadir = s->pass_nadir = 255;
    memset(&ext[j], 0, sizeof(ext[j]));
    ext[j].looking_for_peak = true;
    level[j] = 0;
}

void node_reset_slot(unsigned j) {
    if (j >= NODE_SLOTS) return;
    taskENTER_CRITICAL(&mux);
    reset_slot_locked(j);
    taskEXIT_CRITICAL(&mux);
}

void node_reset_peaks(unsigned j) {
    if (j >= NODE_SLOTS) return;
    taskENTER_CRITICAL(&mux);
    node_slot_status_t *s = &status.slot[j];
    s->peak = s->nadir = s->rssi;
    taskEXIT_CRITICAL(&mux);
}

bool node_pop_extremum(unsigned j, node_extremum_t *e) {
    if (j >= NODE_SLOTS) return false;
    bool have = false;
    taskENTER_CRITICAL(&mux);
    ext_track_t *x = &ext[j];
    if (x->count) {
        *e = x->queue[x->head];
        x->head = (x->head + 1) % EXT_QUEUE;
        x->count--;
        have = true;
    }
    taskEXIT_CRITICAL(&mux);
    return have;
}

void node_force_end_crossing(unsigned j) {
    if (j >= NODE_SLOTS) return;
    taskENTER_CRITICAL(&mux);
    status.slot[j].crossing = false;
    taskEXIT_CRITICAL(&mux);
}

esp_err_t node_set_slot_mhz(unsigned j, uint16_t mhz) {
    if (j >= NODE_SLOTS) return ESP_ERR_INVALID_ARG;
    if (mhz < 5000 || mhz > 6000) mhz = 0;
    node_cfg_t c;
    node_get_cfg(&c);
    if (c.slot[j].mhz == mhz) return ESP_OK;
    c.slot[j].mhz = mhz;
    esp_err_t e = node_set_cfg(&c);
    node_reset_slot(j);
    return e;
}

esp_err_t node_set_slot_levels(unsigned j, int enter, int exit) {
    if (j >= NODE_SLOTS) return ESP_ERR_INVALID_ARG;
    node_cfg_t c;
    node_get_cfg(&c);
    node_slot_cfg_t was = c.slot[j];
    if (enter >= 0) c.slot[j].enter = (uint8_t)enter;
    if (exit >= 0) c.slot[j].exit = (uint8_t)exit;
    if (c.slot[j].enter == was.enter && c.slot[j].exit == was.exit) return ESP_OK;
    /* A host may set enter and exit one at a time, briefly out of order. */
    if (c.slot[j].exit > c.slot[j].enter) {
        taskENTER_CRITICAL(&mux);
        cfg.slot[j] = c.slot[j];
        taskEXIT_CRITICAL(&mux);
        return ESP_OK;
    }
    return node_set_cfg(&c);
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
        /* Give the screen 2 ms a round. The USB tasks (console, LapRF, laps)
         * sit above this one and run as soon as they have work. */
        if (!enabled) vTaskDelay(pdMS_TO_TICKS(50));
        else vTaskDelay(pdMS_TO_TICKS(2));
    }
}

esp_err_t node_start(void) {
    load();
    for (unsigned j = 0; j < NODE_SLOTS; j++) reset_slot_locked(j);
    laps = xQueueCreate(32, sizeof(node_lap_t));
    if (!laps) return ESP_ERR_NO_MEM;
    return xTaskCreate(hop_task, "node_hop", 4096, NULL, 6, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
