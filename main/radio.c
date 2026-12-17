/* Raw receive on the ESP32-C5's own radio. GPL-3.0.
 * Written for this project from the facts in docs/c5-radio-facts.md. */
#include "radio.h"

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

static void receive_on(unsigned mhz) {
    phy_set_chanfreq(mhz, 0);
    phy_stop_tx_tone(1);
    phy_pbus_workmode();
    phy_pbus_xpd_tx_off();
    phy_pbus_xpd_rx_on(1);
    phy_set_rxclk_en(1);
}

esp_err_t radio_init(void) {
    lock = xSemaphoreCreateMutex();
    if (!lock) return ESP_ERR_NO_MEM;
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

esp_err_t radio_tune(unsigned mhz, bool recal) {
    if (mhz < 2300 || mhz > 6000) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (recal || mhz != calibrated_mhz) {
        measure_dc(mhz);
        calibrated_mhz = mhz;
    }
    receive_on(mhz);
    tuned_mhz = mhz;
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
