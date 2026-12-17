/* LapRF protocol. GPL-3.0. See laprf.h and docs/laprf-protocol.md. */
#include "laprf.h"

#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define SOR 0x5A
#define EOR 0x5B
#define ESC 0x5C
#define ESC_OFFSET 0x40

#define TOR_RSSI 0xDA01
#define TOR_RFSETUP 0xDA02
#define TOR_STATE_CONTROL 0xDA04
#define TOR_SETTINGS 0xDA07
#define TOR_PASSING 0xDA09
#define TOR_STATUS 0xDA0A
#define TOR_TIME 0xDA0C

#define F_SLOT 0x01
#define F_RTC_TIME 0x02
#define F_STATUS_FLAGS 0x03
#define F_ENABLE 0x20     /* RF setup */
#define F_FREQUENCY 0x25  /* RF setup */
#define F_RACE_STATE 0x20 /* state control */
#define F_PASS_NUMBER 0x21
#define F_PASS_PEAK 0x22
#define F_VOLTAGE 0x21     /* status */
#define F_STATUS_RSSI 0x22 /* status */
#define F_STATUS_INTERVAL 0x22 /* settings */
#define F_MIN_LAP 0x26         /* settings */

#define MAX_PACKET 256
#define DEFAULT_STATUS_MS 500 /* FPVTrackside drops a timer silent for 5 s */

static laprf_write_fn send;
static volatile bool active;
static volatile uint32_t status_ms = DEFAULT_STATUS_MS;
static uint32_t pass_number;

/* ---- CRC: CRC-16/ARC (poly 0x8005 reflected, init 0) over the unescaped
 * packet with its CRC field zero. ---- */
static uint16_t crc16(const uint8_t *d, unsigned n) {
    uint16_t crc = 0;
    for (unsigned j = 0; j < n; j++) {
        crc ^= d[j];
        for (int k = 0; k < 8; k++) crc = crc & 1 ? (crc >> 1) ^ 0xA001 : crc >> 1;
    }
    return crc;
}

/* ---- Building packets (little-endian fields) ---- */

typedef struct {
    uint8_t b[MAX_PACKET];
    unsigned n;
} pkt_t;

static void pkt_start(pkt_t *p, uint16_t tor) {
    p->n = 0;
    p->b[p->n++] = SOR;
    p->n += 4; /* length, CRC: filled in by pkt_send */
    p->b[p->n++] = tor & 0xff;
    p->b[p->n++] = tor >> 8;
}

static void field(pkt_t *p, uint8_t sig, const void *data, uint8_t len) {
    if (p->n + 2 + len + 1 > MAX_PACKET) return;
    p->b[p->n++] = sig;
    p->b[p->n++] = len;
    memcpy(p->b + p->n, data, len); /* the C5 is little-endian, as the protocol */
    p->n += len;
}
static void f_u8(pkt_t *p, uint8_t sig, uint8_t v) { field(p, sig, &v, 1); }
static void f_u16(pkt_t *p, uint8_t sig, uint16_t v) { field(p, sig, &v, 2); }
static void f_u32(pkt_t *p, uint8_t sig, uint32_t v) { field(p, sig, &v, 4); }
static void f_u64(pkt_t *p, uint8_t sig, uint64_t v) { field(p, sig, &v, 8); }
static void f_float(pkt_t *p, uint8_t sig, float v) { field(p, sig, &v, 4); }

static void pkt_send(pkt_t *p) {
    p->b[p->n++] = EOR;
    p->b[1] = p->n & 0xff;
    p->b[2] = p->n >> 8;
    p->b[3] = p->b[4] = 0;
    uint16_t crc = crc16(p->b, p->n);
    p->b[3] = crc & 0xff;
    p->b[4] = crc >> 8;
    /* Escape SOR, EOR and ESC everywhere but the first and last byte. */
    uint8_t out[2 * MAX_PACKET];
    unsigned m = 0;
    for (unsigned j = 0; j < p->n; j++) {
        uint8_t c = p->b[j];
        if (j && j + 1 < p->n && (c == SOR || c == EOR || c == ESC)) {
            out[m++] = ESC;
            out[m++] = c + ESC_OFFSET;
        } else {
            out[m++] = c;
        }
    }
    if (send) send(out, m);
}

/* LapRF's RSSI scale runs about 500-3000; ours is 0-255. */
static uint16_t laprf_rssi(uint8_t r) {
    return 500 + r * 10;
}

/* The clock, in us. FPVTrackside reads a time answer ending in 000 as us at
 * ms resolution, which is what a LapRF sends, so round to whole ms. */
static uint64_t rtc_us(int64_t t) {
    return (uint64_t)(t / 1000) * 1000;
}

/* ---- Receiving ---- */

static uint8_t rx[MAX_PACKET];
static unsigned rxn;
static bool in_packet, escaped;

bool laprf_in_packet(void) {
    return in_packet;
}
bool laprf_active(void) {
    return active;
}
void laprf_stop(void) {
    active = false;
}

static void reply_time(void) {
    pkt_t p;
    pkt_start(&p, TOR_TIME);
    f_u64(&p, F_RTC_TIME, rtc_us(esp_timer_get_time()));
    pkt_send(&p);
}

static void reply_rfsetup(const uint8_t *slots, unsigned count) {
    node_cfg_t c;
    node_get_cfg(&c);
    pkt_t p;
    pkt_start(&p, TOR_RFSETUP);
    for (unsigned k = 0; k < count; k++) {
        unsigned j = slots[k] - 1;
        f_u8(&p, F_SLOT, slots[k]);
        f_u16(&p, F_ENABLE, c.slot[j].mhz != 0);
        f_u16(&p, F_FREQUENCY, c.slot[j].mhz);
    }
    pkt_send(&p);
}

/* Read a field's value as an unsigned number (little-endian, 1-8 bytes). */
static uint64_t value(const uint8_t *d, uint8_t len) {
    uint64_t v = 0;
    for (int k = len - 1; k >= 0; k--) v = v << 8 | d[k];
    return v;
}

static void handle_packet(const uint8_t *b, unsigned n) {
    if (n < 8 || b[0] != SOR || b[n - 1] != EOR) return;
    if ((unsigned)(b[1] | b[2] << 8) != n) return;
    uint16_t crc = b[3] | b[4] << 8;
    uint8_t copy[MAX_PACKET];
    memcpy(copy, b, n);
    copy[3] = copy[4] = 0;
    if (crc16(copy, n) != crc) return;
    active = true;
    uint16_t tor = b[5] | b[6] << 8;

    int slot = -1;  /* 0-based, from the last slot field */
    bool enable = false, have_enable = false;
    uint8_t asked[NODE_SLOTS];
    unsigned asked_n = 0;
    bool only_slots = true;
    for (unsigned i = 7; i + 1 < n - 1;) {
        uint8_t sig = b[i], len = b[i + 1];
        const uint8_t *d = b + i + 2;
        if (i + 2 + len > n - 1) break;
        i += 2 + len;
        uint64_t v = len <= 8 ? value(d, len) : 0;
        switch (tor) {
        case TOR_TIME:
            if (sig == F_RTC_TIME && len == 0) reply_time();
            break;
        case TOR_RFSETUP:
            if (sig == F_SLOT) {
                slot = v >= 1 && v <= NODE_SLOTS ? (int)v - 1 : -1;
                have_enable = false;
                if (slot >= 0 && asked_n < NODE_SLOTS) asked[asked_n++] = (uint8_t)v;
                break;
            }
            only_slots = false;
            if (slot < 0) break;
            if (sig == F_ENABLE) {
                enable = v != 0;
                have_enable = true;
            } else if (sig == F_FREQUENCY) {
                node_set_slot_mhz(slot, have_enable && !enable ? 0 : (uint16_t)v);
            }
            break;
        case TOR_SETTINGS:
            if (sig == F_MIN_LAP && len == 4) {
                node_cfg_t c;
                node_get_cfg(&c);
                c.min_lap_ms = v > 60000 ? 60000 : (uint16_t)v;
                node_set_cfg(&c);
            } else if (sig == F_STATUS_INTERVAL && len == 2 && v >= 100) {
                status_ms = (uint32_t)v;
            }
            break;
        case TOR_STATE_CONTROL:
            if (sig == F_RACE_STATE) {
                if (v) {
                    pass_number = 0;
                    node_race_start();
                } else {
                    node_race_stop();
                }
            }
            break;
        default: break; /* RSSI stream settings and the rest: not needed */
        }
    }
    if (tor == TOR_RFSETUP && only_slots && asked_n) reply_rfsetup(asked, asked_n);
}

void laprf_byte(uint8_t c) {
    if (!in_packet) {
        if (c != SOR) return;
        in_packet = true;
        escaped = false;
        rxn = 0;
        rx[rxn++] = c;
        return;
    }
    if (c == SOR) { /* a new start: the last packet was cut short */
        rxn = 0;
        rx[rxn++] = c;
        escaped = false;
        return;
    }
    if (c == EOR) {
        in_packet = false;
        if (rxn < MAX_PACKET) {
            rx[rxn++] = c;
            handle_packet(rx, rxn);
        }
        return;
    }
    if (c == ESC) {
        escaped = true;
        return;
    }
    if (escaped) {
        c -= ESC_OFFSET;
        escaped = false;
    }
    if (rxn < MAX_PACKET) rx[rxn++] = c;
    else in_packet = false; /* too long: drop it */
}

/* ---- Sending ---- */

void laprf_send_lap(const node_lap_t *lap) {
    if (!active) return;
    node_status_t st;
    node_get_status(&st);
    pkt_t p;
    pkt_start(&p, TOR_PASSING);
    f_u8(&p, F_SLOT, lap->slot + 1);
    f_u32(&p, F_PASS_NUMBER, ++pass_number);
    f_u16(&p, F_PASS_PEAK, laprf_rssi(lap->peak));
    /* Last: FPVTrackside files the record when it reads the time. */
    f_u64(&p, F_RTC_TIME, (uint64_t)(st.race_start_us + lap->time_us));
    pkt_send(&p);
}

static void send_status(void) {
    node_status_t st;
    node_get_status(&st);
    pkt_t p;
    pkt_start(&p, TOR_STATUS);
    f_u16(&p, F_VOLTAGE, 5000); /* powered by USB */
    for (unsigned j = 0; j < NODE_SLOTS; j++) {
        f_u8(&p, F_SLOT, j + 1);
        f_float(&p, F_STATUS_RSSI, (float)laprf_rssi(st.slot[j].rssi));
    }
    f_u16(&p, F_STATUS_FLAGS, 0);
    pkt_send(&p);
}

static void status_task(void *arg) {
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(status_ms));
        if (active) send_status();
    }
}

void laprf_init(laprf_write_fn write) {
    send = write;
    xTaskCreate(status_task, "laprf_status", 3072, NULL, 3, NULL);
}
