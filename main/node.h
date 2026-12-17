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

/* One turning point of a slot's RSSI: a peak or a nadir, flat for
 * duration_ms from first_ms (ms since boot). The RotorHazard server builds its
 * RSSI history (the marshal page) from these. */
typedef struct {
    bool peak;
    uint8_t level;
    uint32_t first_ms;
    uint16_t duration_ms;
} node_extremum_t;

typedef struct {
    uint8_t rssi;       /* smoothed, now */
    uint8_t peak;       /* highest since start (or since the last reset) */
    uint8_t nadir;      /* lowest since start */
    bool crossing;
    uint16_t laps;      /* passes this race, holeshot included */
    int64_t last_pass_us;
    /* Every pass since the slot was last reset, race or not (RotorHazard
     * counts its own laps from these): */
    uint32_t passes;
    uint32_t pass_ms;   /* time of the last pass, ms since boot */
    uint8_t pass_peak;  /* RSSI at the last pass */
    uint8_t pass_nadir; /* lowest RSSI since the last pass */
    uint32_t pass_gap_ms; /* time between the last two passes (0: fewer than two) */
    uint32_t last_lap_ms; /* the last lap counted this race (0: none yet) */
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

/* Per-slot changes, as a timing host sends them; saved only when changed. */
esp_err_t node_set_slot_mhz(unsigned slot, uint16_t mhz); /* 0 or outside 5000-6000: off */
esp_err_t node_set_slot_levels(unsigned slot, int enter, int exit); /* -1 keeps a level */
/* End a slot's crossing now, without counting a pass. */
void node_force_end_crossing(unsigned slot);
/* Oldest unread extremum of a slot. */
bool node_pop_extremum(unsigned slot, node_extremum_t *e);
/* Start a slot's peak and nadir over from its level now. */
void node_reset_peaks(unsigned slot);
/* Forget a slot's levels, passes and history. */
void node_reset_slot(unsigned slot);

/* Wait up to timeout_ms for the next lap. */
bool node_next_lap(node_lap_t *lap, uint32_t timeout_ms);

static inline uint8_t node_rssi_from_dbfs(float dbfs) {
    float v = (dbfs - NODE_RSSI_FLOOR_DBFS) * NODE_RSSI_PER_DB;
    return v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)(v + 0.5f);
}
