/* The lap timer: hops the radio over up to 8 pilot channels, keeps a smoothed
 * signal level (RSSI) for each, and turns gate passes into laps. GPL-3.0.
 *
 * A pass works like this: the level rises above the slot's ENTER level (the
 * drone is near the gate), the highest level while it stays up is the moment
 * of the pass, and the pass is counted when the level falls below EXIT. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define NODE_SLOTS 8

/* RSSI here is 0..255: 0 at -90 dBFS or below, 3 units per dB. */
#define NODE_RSSI_FLOOR_DBFS (-90.0f)
#define NODE_RSSI_PER_DB 3.0f

typedef struct {
    uint16_t mhz;    /* 0: slot off */
    uint8_t enter;   /* crossing starts at or above this RSSI */
    uint8_t exit;    /* and ends below this */
} node_slot_cfg_t;

typedef struct {
    node_slot_cfg_t slot[NODE_SLOTS];
    uint16_t min_lap_ms; /* a pass sooner than this after the last one is ignored */
    uint8_t smoothing;   /* 0 (none) .. 99 (heavy) */
} node_cfg_t;

typedef struct {
    uint8_t slot;     /* 0..7 */
    uint16_t lap;     /* 0 = first pass after the start (holeshot) */
    int64_t time_us;  /* pass time since race start */
    uint8_t peak;     /* RSSI at the pass */
} node_lap_t;

typedef struct {
    uint8_t rssi;       /* smoothed, now */
    uint8_t peak;       /* highest since start (or since the last reset) */
    uint8_t nadir;      /* lowest since start */
    bool crossing;
    uint16_t laps;      /* passes this race, holeshot included */
    int64_t last_pass_us;
} node_slot_status_t;

typedef struct {
    bool running;           /* hopping */
    bool racing;            /* passes are being counted */
    int64_t race_start_us;  /* esp_timer time */
    uint32_t loop_us;       /* one full round over the enabled slots */
    node_slot_status_t slot[NODE_SLOTS];
} node_status_t;

/* Load the saved settings (or defaults: Raceband R1-R8) and start the hop
 * task. Hopping only runs while node_set_running(true). */
esp_err_t node_start(void);
void node_set_running(bool run);

void node_get_cfg(node_cfg_t *cfg);
/* Apply and save settings. */
esp_err_t node_set_cfg(const node_cfg_t *cfg);

/* Start or stop counting passes. Starting clears the laps. */
void node_race_start(void);
void node_race_stop(void);

void node_get_status(node_status_t *st);

/* Wait up to timeout_ms for the next lap. */
bool node_next_lap(node_lap_t *lap, uint32_t timeout_ms);

static inline uint8_t node_rssi_from_dbfs(float dbfs) {
    float v = (dbfs - NODE_RSSI_FLOOR_DBFS) * NODE_RSSI_PER_DB;
    return v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)(v + 0.5f);
}
