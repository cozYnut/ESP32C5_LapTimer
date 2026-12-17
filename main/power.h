/* VTX power meter: turns a pilot slot's received level into dBm and mW.
 * GPL-3.0.
 *
 * Measuring a VTX's output power needs a cable from the VTX to the timer
 * through a known attenuator (VTX power would swamp the receiver over the
 * air). dBm = level in dBFS + calibration offset + attenuator. The offset
 * comes from one reference: a source of known power on a slot's channel
 * (POWERREF). Until then the screens show dBFS. */
#pragma once
#include <math.h>
#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    bool calibrated;
    float offset_db; /* dBm at the receiver for 0 dBFS */
    float atten_db;  /* attenuator in front of the timer */
} power_cfg_t;

void power_init(void);
void power_get(power_cfg_t *c);
esp_err_t power_set_atten(float db);
/* A known dBm (at the VTX, before the attenuator) is on slot's channel now:
 * work out the offset from the slot's level. */
esp_err_t power_reference(unsigned slot, float dbm);
esp_err_t power_forget(void);
/* dBm at the VTX from a slot's smoothed RSSI (0-255). */
float power_dbm(unsigned rssi);
static inline float power_mw(float dbm) {
    return powf(10.0f, dbm / 10.0f);
}
