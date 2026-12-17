/* Raw receive on the ESP32-C5's own radio. GPL-3.0.
 * Written for this project from the facts in docs/c5-radio-facts.md. */
#include "radio.h"
#include <stdlib.h>

#include <string.h>
#include <sys/lock.h>
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_private/esp_modem_clock.h"
#include "esp_private/phy.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "heap_memory_layout.h"
#include "soc/soc.h"

static const char *TAG = "radio";

/* ---- Memory the dump engine owns -------------------------------------- */
SOC_RESERVE_MEMORY_REGION(0x40820000, 0x40840000, radio_dump_bank);
#define DUMP_WORDS    ((volatile uint32_t *)0x40830000)
#define SRAM_OWNER    0x60095004u
#define MANUAL_GAIN   0x600a702cu
#define FILL_PATTERN  0xa5a0055au
#define GUARD_PATTERN 0x5a5aa5a5u
#define GUARD_WORDS   4u

/* ---- Private PHY functions (CONFIG_ESP_PHY_DEBUG / CERT_TEST) ---------- */
extern void adctrig(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
extern void phy_set_chanfreq(unsigned mhz, unsigned mode);
extern void phy_stop_tx_tone(unsigned);
extern void phy_pbus_workmode(void);
extern void phy_pbus_xpd_tx_off(void);
extern void phy_pbus_xpd_rx_on(unsigned);
extern void phy_set_rxclk_en(unsigned);
extern void phy_set_rx_gain_cal_dc(unsigned, unsigned, void *, void *);
extern void phy_adc_rate_cal_rxdc(void);
extern void phy_set_rx_gain_table(unsigned, unsigned);
extern void __real_phy_chip_set_chan_ana(unsigned);
extern void force_rx_gain(unsigned manual, unsigned code, unsigned unused);
extern unsigned char phy_param[];

/* The RF test library calls this; we expose no test shell. */
int cmd_parse(char *cmd, char *name, int *argc, char **argv) {
    (void)cmd;
    (void)name;
    (void)argc;
    (void)argv;
    return -1;
}

/* While we measure DC, the PHY's own retune must land on our frequency. */
static volatile unsigned measuring_mhz;
void __wrap_phy_chip_set_chan_ana(unsigned mhz) {
    __real_phy_chip_set_chan_ana(measuring_mhz ? measuring_mhz : mhz);
}

static SemaphoreHandle_t lock;
static unsigned tuned_mhz;
static unsigned calibrated_mhz;

/* Re-measure receive DC at mhz (no transmit, IQ coefficients kept). */
static void measure_dc(unsigned mhz) {
    _lock_t phy_lock = phy_get_lock();
    _lock_acquire(&phy_lock);
    measuring_mhz = mhz;
    REG_CLR_BIT(MANUAL_GAIN, 1u << 23);
    __real_phy_chip_set_chan_ana(mhz);
    uint32_t *flags = (uint32_t *)(phy_param + 148);
    *flags &= ~0x280u;
    if (phy_param[42]) { /* 5 GHz */
        phy_set_rx_gain_cal_dc(0, 1, phy_param + 384, phy_param + 912);
    } else {
        phy_set_rx_gain_cal_dc(0, 1, phy_param + 312, phy_param + 896);
        phy_adc_rate_cal_rxdc();
        phy_set_rx_gain_cal_dc(1, 1, phy_param + 348, phy_param + 904);
    }
    *flags |= 0x480u;
    phy_set_rx_gain_table(mhz, 0);
    measuring_mhz = 0;
    _lock_release(&phy_lock);
}

/* Fixed receive gain. Left to itself the PHY's automatic gain lifts weak
 * channels and squeezes strong ones, so RSSI no longer tracks the signal
 * (first board test: every channel read ~200). The highest code the PHY
 * calibrated sits in bits 8-14 of the gain register. */
static bool gain_manual = true;
static unsigned gain_code = 45;

static unsigned gain_max_code(void) {
    unsigned maximum = (REG_READ(MANUAL_GAIN) >> 8) & 127u;
    return maximum < 90u ? maximum : 0u; /* not calibrated yet */
}

static void gain_apply(void) {
    unsigned maximum = gain_max_code();
    unsigned code = gain_code > maximum ? maximum : gain_code;
    force_rx_gain(gain_manual, code, 0);
}

/* Each tune runs the channel setup (it rebuilds the gain table from the DC
 * tables in phy_param), then the receive path, then the gain, which both of
 * the others reset. */
static void receive_on(unsigned mhz) {
    phy_set_chanfreq(mhz, 0);
    phy_stop_tx_tone(1);
    phy_pbus_workmode();
    phy_pbus_xpd_tx_off();
    phy_pbus_xpd_rx_on(1);
    phy_set_rxclk_en(1);
    gain_apply();
}

static bool dc_cache_alloc(void);

esp_err_t radio_init(void) {
    lock = xSemaphoreCreateMutex();
    if (!lock || !dc_cache_alloc()) return ESP_ERR_NO_MEM;
    esp_err_t e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return e;
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "wifi init");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_NULL), TAG, "mode");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start");
    ESP_RETURN_ON_ERROR(esp_wifi_set_ps(WIFI_PS_NONE), TAG, "ps");
    ESP_RETURN_ON_ERROR(esp_wifi_set_promiscuous(true), TAG, "promiscuous");
    ESP_RETURN_ON_ERROR(esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE), TAG, "channel");
    modem_clock_module_enable(PERIPH_BT_MODULE);
    return radio_tune(5800, true);
}

/* Per-frequency DC cache, so hopping between the race channels doesn't
 * re-measure DC at every hop. At 5 GHz a measurement writes two tables in
 * phy_param (+384, 272 bytes and +912, 56 bytes) that the gain-table load
 * reads; saving and putting them back stands in for a new measurement. */
#define DC_A_OFF 384
#define DC_A_LEN 272
#define DC_B_OFF 912
#define DC_B_LEN 56
#define DC_SLOTS 28 /* 8 pilots + 15 scan steps + recognition dwells */
typedef struct {
    uint16_t mhz; /* 0: empty */
    uint32_t used;
    uint8_t a[DC_A_LEN], b[DC_B_LEN];
} dc_slot_t;
static dc_slot_t *dc_cache; /* on the heap: static RAM is tight */
static uint32_t dc_clock;
static uint32_t stat_measures, stat_restores;

static bool dc_cache_alloc(void) {
    if (!dc_cache) dc_cache = calloc(DC_SLOTS, sizeof(dc_slot_t));
    return dc_cache != NULL;
}

static dc_slot_t *dc_find(unsigned mhz) {
    for (unsigned j = 0; dc_cache && j < DC_SLOTS; j++)
        if (dc_cache[j].mhz == mhz) return &dc_cache[j];
    return NULL;
}

static void dc_save(unsigned mhz) {
    if (!dc_cache || !phy_param[42]) return;
    dc_slot_t *slot = dc_find(mhz);
    if (!slot) {
        slot = &dc_cache[0];
        for (unsigned j = 1; j < DC_SLOTS; j++)
            if (dc_cache[j].used < slot->used) slot = &dc_cache[j];
    }
    slot->mhz = mhz;
    slot->used = ++dc_clock;
    memcpy(slot->a, phy_param + DC_A_OFF, DC_A_LEN);
    memcpy(slot->b, phy_param + DC_B_OFF, DC_B_LEN);
}

/* Put back the cached DC tables for mhz. The channel setup in receive_on
 * builds the gain table from them, so nothing else is needed here (the old
 * analog setup and table load here cost ~4 ms a hop). */
static bool dc_restore(unsigned mhz) {
    dc_slot_t *slot = dc_find(mhz);
    if (!slot || mhz < 5000) return false;
    _lock_t phy_lock = phy_get_lock();
    _lock_acquire(&phy_lock);
    memcpy(phy_param + DC_A_OFF, slot->a, DC_A_LEN);
    memcpy(phy_param + DC_B_OFF, slot->b, DC_B_LEN);
    _lock_release(&phy_lock);
    slot->used = ++dc_clock;
    return true;
}

void radio_forget_dc(void) {
    xSemaphoreTake(lock, portMAX_DELAY);
    if (dc_cache) memset(dc_cache, 0, DC_SLOTS * sizeof(dc_slot_t));
    calibrated_mhz = 0;
    xSemaphoreGive(lock);
}

void radio_dc_stats(uint32_t *measures, uint32_t *restores) {
    *measures = stat_measures;
    *restores = stat_restores;
}

static uint32_t tune_count, tune_us_sum, tune_us_max;

void radio_tune_stats(uint32_t *count, uint32_t *avg_us, uint32_t *max_us) {
    *count = tune_count;
    *avg_us = tune_count ? tune_us_sum / tune_count : 0;
    *max_us = tune_us_max;
    tune_count = tune_us_sum = tune_us_max = 0;
}

void radio_set_gain(bool manual, unsigned code) {
    xSemaphoreTake(lock, portMAX_DELAY);
    gain_manual = manual;
    gain_code = code > 127 ? 127 : code;
    _lock_t phy_lock = phy_get_lock();
    _lock_acquire(&phy_lock);
    gain_apply();
    _lock_release(&phy_lock);
    xSemaphoreGive(lock);
}

void radio_get_gain(bool *manual, unsigned *code, unsigned *max_code) {
    *manual = gain_manual;
    unsigned maximum = gain_max_code();
    *code = gain_code > maximum ? maximum : gain_code;
    *max_code = maximum;
}

esp_err_t radio_tune(unsigned mhz, bool recal) {
    if (mhz < 2300 || mhz > 6000) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(lock, portMAX_DELAY);
    int64_t t0 = esp_timer_get_time();
    _lock_t phy_lock = phy_get_lock();
    if (recal || mhz != calibrated_mhz) {
        if (recal || !dc_restore(mhz)) {
            measure_dc(mhz);
            dc_save(mhz);
            stat_measures++;
        } else {
            stat_restores++;
        }
        calibrated_mhz = mhz;
    }
    _lock_acquire(&phy_lock);
    receive_on(mhz);
    _lock_release(&phy_lock);
    tuned_mhz = mhz;
    uint32_t took = (uint32_t)(esp_timer_get_time() - t0);
    tune_count++;
    tune_us_sum += took;
    if (took > tune_us_max) tune_us_max = took;
    xSemaphoreGive(lock);
    return ESP_OK;
}

unsigned radio_frequency(void) {
    return tuned_mhz;
}

uint32_t radio_rate_hz(radio_rate_t rate) {
    static const uint32_t hz[] = {80000000, 40000000, 20000000, 10000000, 8000000, 4000000};
    return (unsigned)rate < sizeof(hz) / sizeof(hz[0]) ? hz[rate] : 0;
}

esp_err_t radio_capture(unsigned n, radio_rate_t rate, const uint32_t **words, uint32_t *elapsed_us) {
    if (!n || n > RADIO_MAX_SAMPLES || !radio_rate_hz(rate)) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(lock, portMAX_DELAY);
    for (unsigned j = 0; j < n; j++) DUMP_WORDS[j] = FILL_PATTERN;
    for (unsigned j = 0; j < GUARD_WORDS; j++) DUMP_WORDS[n + j] = GUARD_PATTERN ^ j;

    uint32_t owner = REG_READ(SRAM_OWNER);
    int64_t t0 = esp_timer_get_time();
    adctrig(n - 1, 0, 0, (uint32_t)rate * 2u, 0, 0, 0, 0, 0);
    uint32_t took = (uint32_t)(esp_timer_get_time() - t0);
    REG_WRITE(SRAM_OWNER, owner);

    esp_err_t result = ESP_OK;
    for (unsigned j = 0; j < n && result == ESP_OK; j++)
        if (DUMP_WORDS[j] == FILL_PATTERN) result = ESP_ERR_TIMEOUT;
    for (unsigned j = 0; j < GUARD_WORDS && result == ESP_OK; j++)
        if (DUMP_WORDS[n + j] != (GUARD_PATTERN ^ j)) result = ESP_ERR_INVALID_SIZE;
    xSemaphoreGive(lock);

    if (elapsed_us) *elapsed_us = took;
    if (words) *words = (const uint32_t *)DUMP_WORDS;
    return result;
}
