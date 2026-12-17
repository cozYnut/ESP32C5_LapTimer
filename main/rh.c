/* RotorHazard node protocol. GPL-3.0. See rh.h and
 * docs/rotorhazard-node-protocol.md. */
#include "rh.h"

#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "node.h"

/* Command bytes. Reads are 0x00-0x50, writes above. */
#define CMD_ADDRESS 0x00
#define CMD_FREQUENCY 0x03
#define CMD_RX_REGISTER 0x04
#define CMD_LAP_STATS 0x05
#define CMD_LAP_PASS_STATS 0x0D
#define CMD_LAP_EXTREMUMS 0x0E
#define CMD_FEATURE_FLAGS 0x11
#define CMD_REVISION 0x22
#define CMD_NODE_PEAK 0x23
#define CMD_NODE_NADIR 0x24
#define CMD_ENTER_AT 0x31
#define CMD_EXIT_AT 0x32
#define CMD_TIME_MS 0x33
#define CMD_NODE_COUNT 0x39
#define CMD_CUR_NODE 0x3A
#define CMD_SLOT_INDEX 0x3C
#define CMD_FW_VERSION 0x3D
#define CMD_FW_DATE 0x3E
#define CMD_FW_TIME 0x3F
#define CMD_FW_PROC 0x40
#define CMD_W_FREQUENCY 0x51
#define CMD_W_ENTER_AT 0x71
#define CMD_W_EXIT_AT 0x72
#define CMD_W_STATUS_MSG 0x75
#define CMD_W_END_CROSSING 0x78
#define CMD_W_RESET_PAIRED 0x79
#define CMD_W_CUR_NODE 0x7A
#define CMD_W_BOOTLOADER 0x7E

#define REVISION_MARK 0x25 /* high byte of the revision answer */
#define API_LEVEL 36
#define TEXT_LEN 16
#define WRITE_TIMEOUT_MS 100
/* The server reads pass stats and then extremums, and dates both by the
 * second answer. Answering the second from the first one's clock keeps the
 * two consistent. */
#define PAIR_WINDOW_MS 50

static rh_write_fn send;
static unsigned cur;                       /* the slot commands address */
static uint16_t reported_mhz[NODE_SLOTS];  /* what the server last set */
static uint32_t stats_read_ms[NODE_SLOTS];
static bool stats_pending[NODE_SLOTS];
static uint8_t wcmd, wlen, wgot, wbuf[3];
static uint32_t wstart_ms, last_cmd_ms;

static uint8_t reply[32];
static unsigned rn;

static void u8(uint8_t v) {
    if (rn < sizeof(reply)) reply[rn++] = v;
}
static void u16(uint16_t v) {
    u8(v >> 8);
    u8(v & 0xff);
}
static void u32(uint32_t v) {
    u16(v >> 16);
    u16(v & 0xffff);
}
static void text(const char *t) {
    for (unsigned j = 0; j < TEXT_LEN; j++) u8(*t ? (uint8_t)*t++ : 0);
}
static uint16_t ago(uint32_t now, uint32_t then) {
    int32_t d = (int32_t)(now - then);
    return d <= 0 ? 0 : d > 65535 ? 65535 : (uint16_t)d;
}
/* The server takes 0 and 255 as "no reading". */
static uint8_t level(uint8_t v) {
    return v < 1 ? 1 : v > 254 ? 254 : v;
}

void rh_init(rh_write_fn write) {
    send = write;
    node_cfg_t c;
    node_get_cfg(&c);
    static const uint16_t raceband[NODE_SLOTS] = {5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917};
    for (unsigned j = 0; j < NODE_SLOTS; j++) reported_mhz[j] = c.slot[j].mhz ? c.slot[j].mhz : raceband[j];
}

static void pass_stats(const node_status_t *st, uint32_t now) {
    const node_slot_status_t *s = &st->slot[cur];
    u8((uint8_t)s->passes);
    u16(s->passes ? ago(now, s->pass_ms) : 0);
    u8(level(s->rssi));
    u8(level(s->peak));
    u8(level(s->pass_peak));
    u16(st->loop_us > 65535 ? 65535 : (uint16_t)st->loop_us);
}

static void extremums(const node_status_t *st, uint32_t now) {
    const node_slot_status_t *s = &st->slot[cur];
    node_extremum_t e;
    bool have = node_pop_extremum(cur, &e);
    u8((s->crossing ? 0x01 : 0) | (have && e.peak ? 0x02 : 0));
    u8(level(s->pass_nadir));
    u8(level(s->nadir));
    u8(have ? e.level : 0);
    u16(have ? ago(now, e.first_ms) : 0);
    u16(have ? e.duration_ms : 0);
}

static void answer(uint8_t cmd, uint32_t now) {
    node_status_t st;
    node_get_status(&st);
    node_cfg_t c;
    node_get_cfg(&c);
    char buf[TEXT_LEN + 1];
    rn = 0;
    switch (cmd) {
    case CMD_ADDRESS: u8(0); break;
    case CMD_FREQUENCY: u16(reported_mhz[cur]); break;
    case CMD_RX_REGISTER: u8(c.slot[cur].mhz != 0); break;
    case CMD_LAP_STATS:
        pass_stats(&st, now);
        extremums(&st, now);
        break;
    case CMD_LAP_PASS_STATS:
        pass_stats(&st, now);
        stats_read_ms[cur] = now;
        stats_pending[cur] = true;
        break;
    case CMD_LAP_EXTREMUMS: {
        bool paired = stats_pending[cur] && now - stats_read_ms[cur] < PAIR_WINDOW_MS;
        stats_pending[cur] = false;
        extremums(&st, paired ? stats_read_ms[cur] : now);
        break;
    }
    case CMD_FEATURE_FLAGS: u16(0); break; /* nothing the server could update or flash */
    case CMD_REVISION: u16((REVISION_MARK << 8) | API_LEVEL); break;
    case CMD_NODE_PEAK: u8(level(st.slot[cur].peak)); break;
    case CMD_NODE_NADIR: u8(level(st.slot[cur].nadir)); break;
    case CMD_ENTER_AT: u8(c.slot[cur].enter); break;
    case CMD_EXIT_AT: u8(c.slot[cur].exit); break;
    case CMD_TIME_MS: u32(now); break;
    case CMD_NODE_COUNT: u8(NODE_SLOTS); break;
    case CMD_CUR_NODE:
    case CMD_SLOT_INDEX: u8((uint8_t)cur); break;
    case CMD_FW_VERSION: text(esp_app_get_description()->version); break;
    case CMD_FW_DATE: text(__DATE__); break;
    case CMD_FW_TIME: text(__TIME__); break;
    case CMD_FW_PROC:
        snprintf(buf, sizeof(buf), "ESP32C5 Timer");
        text(buf);
        break;
    default: return; /* unknown read: no answer */
    }
    uint8_t sum = 0;
    for (unsigned j = 0; j < rn; j++) sum += reply[j];
    u8(sum);
    if (send) send(reply, rn);
}

static void apply(uint8_t cmd, const uint8_t *d) {
    switch (cmd) {
    case CMD_W_FREQUENCY: {
        uint16_t mhz = (uint16_t)(d[0] << 8 | d[1]);
        if (mhz < 100 || mhz > 9999) break;
        reported_mhz[cur] = mhz;
        node_set_slot_mhz(cur, mhz); /* outside 5000-6000 (the server's "off"): slot off */
        break;
    }
    case CMD_W_ENTER_AT: node_set_slot_levels(cur, d[0], -1); break;
    case CMD_W_EXIT_AT: node_set_slot_levels(cur, -1, d[0]); break;
    case CMD_W_END_CROSSING: node_force_end_crossing(cur); break;
    case CMD_W_CUR_NODE:
        if (d[0] < NODE_SLOTS) cur = d[0];
        break;
    default: break; /* status message, paired-node reset, bootloader: nothing to do */
    }
}

static unsigned payload_len(uint8_t cmd) {
    switch (cmd) {
    case CMD_W_FREQUENCY:
    case CMD_W_STATUS_MSG: return 2;
    case CMD_W_ENTER_AT:
    case CMD_W_EXIT_AT:
    case CMD_W_END_CROSSING:
    case CMD_W_RESET_PAIRED:
    case CMD_W_CUR_NODE:
    case CMD_W_BOOTLOADER: return 1;
    default: return 0;
    }
}

bool rh_busy(void) {
    return wlen != 0;
}

uint32_t rh_last_command_ms(void) {
    return last_cmd_ms;
}

void rh_byte(uint8_t b, uint32_t now) {
    if (wlen) {
        wbuf[wgot++] = b;
        if (wgot < wlen) return;
        uint8_t sum = 0;
        for (unsigned j = 0; j + 1 < wlen; j++) sum += wbuf[j];
        bool ok = sum == wbuf[wlen - 1];
        wlen = 0;
        if (ok) {
            last_cmd_ms = now ? now : 1;
            apply(wcmd, wbuf);
        }
        return;
    }
    if (b <= 0x50) {
        last_cmd_ms = now ? now : 1;
        answer(b, now);
        return;
    }
    unsigned n = payload_len(b);
    if (!n) return; /* unknown write: ignored */
    wcmd = b;
    wlen = (uint8_t)(n + 1); /* payload and checksum */
    wgot = 0;
    wstart_ms = now;
}

void rh_poll(uint32_t now) {
    if (wlen && now - wstart_ms > WRITE_TIMEOUT_MS) wlen = 0;
}
