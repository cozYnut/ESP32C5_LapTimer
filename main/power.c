/* VTX power meter calibration. GPL-3.0. See power.h. */
#include "power.h"

#include "node.h"
#include "nvs.h"

static power_cfg_t cfg;

static esp_err_t save(void) {
    nvs_handle_t h;
    esp_err_t e = nvs_open("power", NVS_READWRITE, &h);
    if (e != ESP_OK) return e;
    e = nvs_set_blob(h, "cfg", &cfg, sizeof(cfg));
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e;
}

void power_init(void) {
    cfg = (power_cfg_t){.calibrated = false, .offset_db = 0, .atten_db = 0};
    nvs_handle_t h;
    if (nvs_open("power", NVS_READONLY, &h) != ESP_OK) return;
    power_cfg_t saved;
    size_t len = sizeof(saved);
    if (nvs_get_blob(h, "cfg", &saved, &len) == ESP_OK && len == sizeof(saved)) cfg = saved;
    nvs_close(h);
}

void power_get(power_cfg_t *c) {
    *c = cfg;
}

esp_err_t power_set_atten(float db) {
    if (db < 0 || db > 100) return ESP_ERR_INVALID_ARG;
    cfg.atten_db = db;
    return save();
}

static float dbfs_of(unsigned rssi) {
    return rssi / NODE_RSSI_PER_DB + NODE_RSSI_FLOOR_DBFS;
}

esp_err_t power_reference(unsigned slot, float dbm) {
    if (slot >= NODE_SLOTS) return ESP_ERR_INVALID_ARG;
    node_status_t st;
    node_get_status(&st);
    unsigned r = st.slot[slot].rssi;
    /* Too weak or clipped readings can't calibrate anything. */
    if (r < 30 || r > 240) return ESP_ERR_INVALID_STATE;
    cfg.offset_db = dbm - cfg.atten_db - dbfs_of(r);
    cfg.calibrated = true;
    return save();
}

esp_err_t power_forget(void) {
    cfg.calibrated = false;
    cfg.offset_db = 0;
    return save();
}

float power_dbm(unsigned rssi) {
    return dbfs_of(rssi) + cfg.offset_db + cfg.atten_db;
}
