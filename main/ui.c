/* Screens. They only display; the BOOT button flips to the next one. GPL-3.0.
 * Style: dark background, white text, one colour per pilot (race style B).
 * Picked by Eyal from the plan: race B, signal S1 and S2, spectrum P1,
 * channels C1, settings T2, power meter M1 and M2. */
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app.h"
#include "display.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "node.h"
#include "laprf.h"
#include "power.h"
#include "rh.h"
#include "scanner.h"

#define BG      RGB(11, 13, 16)
#define CARD    RGB(26, 29, 34)
#define WHITE   RGB(255, 255, 255)
#define GREY    RGB(170, 170, 170)
#define DIM     RGB(70, 74, 80)
#define ACCENT  RGB(66, 212, 244)
#define WARN    RGB(245, 130, 49)
#define REFRESH_MS 100

static const uint16_t pilot[NODE_SLOTS] = {
    RGB(230, 25, 75),  RGB(60, 180, 75),  RGB(255, 225, 25), RGB(67, 99, 216),
    RGB(245, 130, 49), RGB(176, 74, 216), RGB(66, 212, 244), RGB(240, 50, 230),
};

static const char *const names[SCREEN_COUNT] = {
    "RACE", "SIGNAL", "SIGNAL TRACE", "SPECTRUM", "CHANNELS", "SETTINGS", "POWER", "POWER GAUGE", "RADIO TEST",
};

static volatile screen_t current = SCREEN_RACE;
static portMUX_TYPE status_mux = portMUX_INITIALIZER_UNLOCKED;
static ui_radio_status_t radio_status;

const char *ui_screen_name(screen_t s) {
    return s < SCREEN_COUNT ? names[s] : "?";
}
screen_t ui_screen(void) {
    return current;
}
void ui_set_screen(screen_t s) {
    if (s < SCREEN_COUNT) current = s;
}
void ui_next_screen(void) {
    current = (screen_t)((current + 1) % SCREEN_COUNT);
}
void ui_set_radio_status(const ui_radio_status_t *s) {
    taskENTER_CRITICAL(&status_mux);
    radio_status = *s;
    taskEXIT_CRITICAL(&status_mux);
}

/* ---- Shared bits ---- */

/* What every screen gets each refresh. */
typedef struct {
    node_status_t st;
    node_cfg_t cfg;
    uint32_t now_ms;
    bool rh_connected; /* a RotorHazard server spoke in the last 3 s */
    int follow;        /* S2 and M2: the slot shown (-1: none) */
} view_t;

static void header(const char *title) {
    gfx_text(10, 8, title, WHITE, 2);
}

static void header_right(const char *text, uint16_t color) {
    gfx_text(DISPLAY_W - 10 - gfx_text_width(text, 2), 8, text, color, 2);
}

static void dashed(int x, int y, int w, uint16_t color) {
    for (int k = 0; k < w; k += 7) gfx_hline(x + k, y, k + 4 <= w ? 4 : w - k, color);
}

/* Band and channel name of a frequency, e.g. "R3"; Raceband wins a tie. */
static const char bands[] = "RABEF";
static const uint16_t band_mhz[5][8] = {
    {5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917},
    {5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725},
    {5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866},
    {5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945},
    {5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880},
};
static void channel_name(uint16_t mhz, char *out, size_t n) {
    for (unsigned b = 0; b < 5; b++)
        for (unsigned c = 0; c < 8; c++)
            if (band_mhz[b][c] == mhz) {
                snprintf(out, n, "%c%u", bands[b], c + 1);
                return;
            }
    snprintf(out, n, mhz ? "%u" : "OFF", mhz);
}

static float dbfs_of(uint8_t rssi) {
    return rssi / NODE_RSSI_PER_DB + NODE_RSSI_FLOOR_DBFS;
}

/* Seconds with one decimal: "21.4", or "1:02.5" from a minute up. */
static void lap_text(uint32_t ms, char *out, size_t n) {
    if (ms >= 60000)
        snprintf(out, n, "%u:%02u.%u", (unsigned)(ms / 60000), (unsigned)(ms / 1000 % 60), (unsigned)(ms / 100 % 10));
    else
        snprintf(out, n, "%u.%u", (unsigned)(ms / 1000), (unsigned)(ms / 100 % 10));
}

/* ---- RSSI history for S2 (all slots, so switching slot shows its past) ---- */

#define TRACE_W 300 /* one sample per refresh: 30 s */
static uint8_t *trace;  /* NODE_SLOTS * TRACE_W, on the heap */
static unsigned trace_head;

static void trace_add(const node_status_t *st) {
    if (!trace) return;
    for (unsigned j = 0; j < NODE_SLOTS; j++) trace[j * TRACE_W + trace_head] = st->slot[j].rssi;
    trace_head = (trace_head + 1) % TRACE_W;
}

/* The slot S2 and M2 show: the strongest signal, kept for 3 s once chosen
 * so the view doesn't flicker between pilots. */
static int follow_slot(const view_t *v) {
    static int slot = -1;
    static uint32_t since;
    int best = -1;
    for (unsigned j = 0; j < NODE_SLOTS; j++)
        if (v->cfg.slot[j].mhz && (best < 0 || v->st.slot[j].rssi > v->st.slot[best].rssi)) best = (int)j;
    if (slot < 0 || !v->cfg.slot[slot].mhz || (best != slot && v->now_ms - since > 3000)) {
        if (best != slot) since = v->now_ms;
        slot = best;
    }
    return slot;
}

/* ---- Race (style B): pilot cards ---- */

static void paint_race(void *ctx) {
    const view_t *v = ctx;
    char line[24], name[8];
    bool racing = v->st.racing;
    unsigned lap = 0;
    for (unsigned j = 0; j < NODE_SLOTS; j++) {
        unsigned n = racing ? v->st.slot[j].laps : v->st.slot[j].passes;
        if (n > lap) lap = n;
    }
    if (racing) {
        uint32_t t = (uint32_t)((esp_timer_get_time() - v->st.race_start_us) / 1000);
        snprintf(line, sizeof(line), "LAP %u", lap ? lap - 1 : 0);
        header(line);
        snprintf(line, sizeof(line), "%02u:%02u.%u", (unsigned)(t / 60000), (unsigned)(t / 1000 % 60),
                 (unsigned)(t / 100 % 10));
        header_right(line, WHITE);
    } else {
        header(laprf_active() ? "LAPRF" : v->rh_connected ? "ROTORHAZARD" : "READY");
        header_right(v->st.running ? "TIMING" : "STOPPED", v->st.running ? ACCENT : WARN);
    }
    for (unsigned j = 0; j < NODE_SLOTS; j++) {
        int x = 4 + (j % 4) * 79, y = 30 + (j / 4) * 72;
        const node_slot_status_t *s = &v->st.slot[j];
        bool on = v->cfg.slot[j].mhz != 0;
        gfx_fill(x, y, 75, 68, CARD);
        gfx_fill(x, y, 75, 5, on ? pilot[j] : DIM);
        channel_name(v->cfg.slot[j].mhz, name, sizeof(name));
        unsigned n = racing ? s->laps : s->passes;
        if (on) snprintf(line, sizeof(line), "%s L%u", name, racing && n ? n - 1 : n);
        else snprintf(line, sizeof(line), "OFF");
        gfx_text(x + 6, y + 12, line, on ? GREY : DIM, 1);
        uint32_t ms = racing ? s->last_lap_ms : s->pass_gap_ms;
        if (!on) continue;
        if (ms) lap_text(ms, line, sizeof(line));
        else snprintf(line, sizeof(line), "-");
        int scale = gfx_text_width(line, 3) <= 66 ? 3 : 2;
        gfx_text(x + 6, y + 30, line, WHITE, scale);
        if (s->crossing) gfx_fill(x + 6, y + 60, 63, 3, pilot[j]); /* at the gate now */
    }
}

/* ---- S1: all seats, bars with enter and exit marks ---- */

static void paint_signal(void *ctx) {
    const view_t *v = ctx;
    char name[8];
    header("SIGNAL");
    const int top = 34, base = 152, h = base - top;
    for (unsigned j = 0; j < NODE_SLOTS; j++) {
        int x = 14 + j * 38;
        const node_slot_cfg_t *c = &v->cfg.slot[j];
        if (c->mhz) {
            int bh = v->st.slot[j].rssi * h / 255;
            gfx_fill(x, base - bh, 26, bh, pilot[j]);
            dashed(x - 4, base - c->enter * h / 255, 34, WHITE);
            dashed(x - 4, base - c->exit * h / 255, 34, GREY);
        }
        channel_name(c->mhz, name, sizeof(name));
        gfx_text(x + 13 - gfx_text_width(name, 1) / 2, base + 8, name, c->mhz ? GREY : DIM, 1);
    }
    gfx_text(DISPLAY_W - 10 - gfx_text_width("ENTER  EXIT", 1), 12, "ENTER", WHITE, 1);
    gfx_text(DISPLAY_W - 10 - gfx_text_width("EXIT", 1), 12, "EXIT", GREY, 1);
}

/* ---- S2: one seat's signal over time ---- */

static void paint_signal_trace(void *ctx) {
    const view_t *v = ctx;
    char line[40], name[8];
    int j = v->follow;
    if (j < 0) {
        header("SIGNAL TRACE");
        gfx_text(10, 80, "NO CHANNELS ON", GREY, 2);
        return;
    }
    const node_slot_cfg_t *c = &v->cfg.slot[j];
    channel_name(c->mhz, name, sizeof(name));
    snprintf(line, sizeof(line), "%s %u", name, c->mhz);
    gfx_text(10, 8, line, pilot[j], 2);
    snprintf(line, sizeof(line), "ENTER %u EXIT %u", c->enter, c->exit);
    gfx_text(DISPLAY_W - 10 - gfx_text_width(line, 1), 12, line, GREY, 1);
    const int x0 = 10, top = 30, base = 164, h = base - top;
    dashed(x0, base - c->enter * h / 255, TRACE_W, WHITE);
    dashed(x0, base - c->exit * h / 255, TRACE_W, GREY);
    if (!trace) return;
    int prev = -1;
    for (unsigned k = 0; k < TRACE_W; k++) {
        int y = base - trace[j * TRACE_W + (trace_head + k) % TRACE_W] * h / 255;
        if (prev >= 0) { /* join to the previous sample */
            int lo = y < prev ? y : prev, hi = y < prev ? prev : y;
            gfx_vline(x0 + k, lo, hi - lo + 2, pilot[j]);
        }
        prev = y;
    }
}

/* ---- P1: sweep ---- */

static float *sweep_copy; /* SCAN_POINTS, on the heap */

static int cmp_level(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

/* The sweep fills the screen down to the channel names. The noise floor is
 * not drawn: the plot starts 8 dB above the sweep's median (board test, 332
 * empty sweeps: 99.9% of points within 5.1 dB of it) and tops out at
 * -10 dBFS. */
#define SPEC_X0 10
#define SPEC_TOP 32
#define SPEC_BASE 136
#define SPEC_ABOVE_FLOOR_DB 8.0f
#define SPEC_TOP_DBFS -10.0f

static void paint_spectrum(void *ctx) {
    const view_t *v = ctx;
    header("SPECTRUM");
    bool scanning = app_radio_user() == APP_MODE_SCAN;
    header_right(scanning ? "5645-5945" : "PAUSED", scanning ? GREY : WARN);
    const int x0 = SPEC_X0, top = SPEC_TOP, base = SPEC_BASE, h = base - top;
    gfx_fill(x0, top, SCAN_POINTS, h, CARD);
    /* Raceband guide lines, so a peak can be read against a channel. */
    for (unsigned c = 0; c < 8; c++) gfx_vline(x0 + band_mhz[0][c] - SCAN_START_MHZ, top, h, BG);
    uint32_t n = 0;
    bool have = sweep_copy && scanner_get_sweep(sweep_copy, &n);
    if (!scanning && !have) {
        gfx_text(x0 + 10, top + 30, "SCAN PAUSED WHILE TIMING", GREY, 1);
        gfx_text(x0 + 10, top + 44, "(RACE, ROTORHAZARD OR LAPRF)", DIM, 1);
    } else if (!have) {
        gfx_text(x0 + 10, top + 40, "SCANNING...", GREY, 2);
    } else {
        static float sorted[SCAN_POINTS];
        memcpy(sorted, sweep_copy, sizeof(sorted));
        qsort(sorted, SCAN_POINTS, sizeof(float), cmp_level);
        float lo = sorted[SCAN_POINTS / 2] + SPEC_ABOVE_FLOOR_DB;
        float hi = SPEC_TOP_DBFS > lo + 20.0f ? SPEC_TOP_DBFS : lo + 20.0f;
        for (int k = 0; k < SCAN_POINTS; k++) {
            float f = (sweep_copy[k] - lo) / (hi - lo);
            int bh = f <= 0 ? 0 : f >= 1 ? h : (int)(f * h);
            if (bh) gfx_vline(x0 + k, base - bh, bh, ACCENT);
        }
    }
    /* What recognition named, above each signal. */
    if (have) {
        recog_result_t sig[4];
        unsigned ns = scanner_get_signals(sig, 4);
        char label[24];
        int last_x = -100;
        for (unsigned i = 0; i < ns; i++) {
            recog_label(&sig[i], label, sizeof(label));
            int w = gfx_text_width(label, 1);
            int x = x0 + sig[i].block.centre_mhz - SCAN_START_MHZ - w / 2;
            if (x < x0) x = x0;
            if (x + w > x0 + SCAN_POINTS) x = x0 + SCAN_POINTS - w;
            int y = abs(x - last_x) < w + 4 ? top + 12 : top + 3; /* stagger neighbours */
            gfx_text(x, y, label, sig[i].kind == SIG_WIFI_BUSY || sig[i].kind == SIG_WIFI_IDLE ? WARN : WHITE, 1);
            last_x = x;
        }
    }
    /* Channel names along the bottom: Raceband R1-R8, in the pilot's colour
     * where a pilot uses it, and pilots on other channels in a second row. */
    char name[8];
    for (unsigned c = 0; c < 8; c++) {
        int mhz = band_mhz[0][c], k = mhz - SCAN_START_MHZ;
        uint16_t colour = GREY;
        for (unsigned j = 0; j < NODE_SLOTS; j++)
            if (v->cfg.slot[j].mhz == mhz) colour = pilot[j];
        snprintf(name, sizeof(name), "R%u", c + 1);
        int w = gfx_text_width(name, 2), x = x0 + k - w / 2;
        if (x < 0) x = 0;
        if (x + w > DISPLAY_W) x = DISPLAY_W - w;
        gfx_fill(x0 + k - 1, base, 3, 5, colour);
        gfx_text(x, base + 7, name, colour, 2);
    }
    int last_x = -100;
    for (unsigned j = 0; j < NODE_SLOTS; j++) {
        int mhz = v->cfg.slot[j].mhz, k = mhz - SCAN_START_MHZ;
        bool raceband = false;
        for (unsigned c = 0; c < 8; c++) raceband |= band_mhz[0][c] == mhz;
        if (!mhz || raceband || k < 0 || k >= SCAN_POINTS) continue;
        channel_name((uint16_t)mhz, name, sizeof(name));
        int w = gfx_text_width(name, 1), x = x0 + k - w / 2;
        if (x < 0) x = 0;
        if (x + w > DISPLAY_W) x = DISPLAY_W - w;
        if (x < last_x + 2) x = last_x + 2;
        gfx_fill(x0 + k - 1, base, 3, 5, pilot[j]);
        gfx_text(x, base + 25, name, pilot[j], 1);
        last_x = x + w;
    }
}

/* ---- C1: seat list ---- */

static void paint_channels(void *ctx) {
    const view_t *v = ctx;
    char line[24], name[8];
    header("CHANNELS");
    for (unsigned j = 0; j < NODE_SLOTS; j++) {
        int x = 12 + (j / 4) * 156, y = 40 + (j % 4) * 32;
        uint16_t mhz = v->cfg.slot[j].mhz;
        gfx_fill(x, y, 12, 12, mhz ? pilot[j] : DIM);
        channel_name(mhz, name, sizeof(name));
        if (mhz) snprintf(line, sizeof(line), "%u %s %u", j + 1, name, mhz);
        else snprintf(line, sizeof(line), "%u OFF", j + 1);
        gfx_text(x + 20, y, line, mhz ? WHITE : DIM, 2);
    }
}

/* ---- T2: settings tiles (shown, set from the computer) ---- */

static void tile(unsigned i, const char *key, const char *value) {
    int x = 4 + (i % 3) * 105, y = 32 + (i / 3) * 70;
    gfx_fill(x, y, 101, 66, CARD);
    gfx_text(x + 8, y + 10, key, GREY, 1);
    gfx_text(x + 8, y + 34, value, WHITE, gfx_text_width(value, 3) <= 88 ? 3 : 2);
}

static void paint_settings(void *ctx) {
    const view_t *v = ctx;
    char buf[16];
    header("SETTINGS");
    tile(0, "LINK", laprf_active() ? "LAPRF" : v->rh_connected ? "RH" : "USB");
    snprintf(buf, sizeof(buf), "%u.%uS", v->cfg.min_lap_ms / 1000, v->cfg.min_lap_ms / 100 % 10);
    tile(1, "MIN LAP", buf);
    snprintf(buf, sizeof(buf), "%u", v->cfg.smoothing);
    tile(2, "SMOOTHING", buf);
    unsigned on = 0;
    for (unsigned j = 0; j < NODE_SLOTS; j++) on += v->cfg.slot[j].mhz != 0;
    snprintf(buf, sizeof(buf), "%u", on);
    tile(3, "PILOTS", buf);
    tile(4, "MODE", app_radio_user() == APP_MODE_TEST ? "TEST" : app_radio_user() == APP_MODE_SCAN ? "SCAN" : "TIMER");
    snprintf(buf, sizeof(buf), "%u", (unsigned)(v->st.loop_us / 1000));
    tile(5, "ROUND MS", buf);
}

/* ---- M1 and M2: power meter. Until it is calibrated (POWERREF) they
 * show the received level in dBFS. ---- */

static void paint_power_table(void *ctx) {
    const view_t *v = ctx;
    char line[40], name[8];
    power_cfg_t pc;
    power_get(&pc);
    header("POWER");
    if (pc.calibrated) snprintf(line, sizeof(line), "%.0f DB ATT", (double)pc.atten_db);
    header_right(pc.calibrated ? line : "NOT CALIBRATED", pc.calibrated ? GREY : WARN);
    for (unsigned j = 0; j < NODE_SLOTS; j++) {
        int y = 36 + j * 16;
        uint16_t mhz = v->cfg.slot[j].mhz;
        uint8_t r = v->st.slot[j].rssi;
        gfx_fill(12, y, 8, 8, mhz ? pilot[j] : DIM);
        channel_name(mhz, name, sizeof(name));
        if (!mhz) {
            snprintf(line, sizeof(line), "%u OFF", j + 1);
        } else if (!pc.calibrated) {
            snprintf(line, sizeof(line), "%-3s %u  %6.1f DBFS", name, mhz, (double)dbfs_of(r));
        } else if (r < 10) {
            snprintf(line, sizeof(line), "%-3s %u  NO SIGNAL", name, mhz);
        } else {
            float dbm = power_dbm(r);
            snprintf(line, sizeof(line), "%-3s %u  %5.0f MW  %5.1f DBM", name, mhz, (double)power_mw(dbm), (double)dbm);
        }
        gfx_text(28, y, line, mhz ? WHITE : DIM, 1);
    }
}

/* A half-ring gauge from the left (0) to the right (1). */
static void gauge(int cx, int cy, int r, float frac, uint16_t on, uint16_t off) {
    for (int a = 0; a <= 180; a += 2) {
        float t = a * (float)M_PI / 180.0f;
        int x = cx - (int)lroundf(r * cosf(t)), y = cy - (int)lroundf(r * sinf(t));
        gfx_fill(x - 5, y - 5, 10, 10, a <= frac * 180 ? on : off);
    }
}

static void paint_power_gauge(void *ctx) {
    const view_t *v = ctx;
    char line[24], name[8];
    int j = v->follow;
    power_cfg_t pc;
    power_get(&pc);
    header("POWER");
    if (j < 0) {
        gfx_text(10, 80, "NO CHANNELS ON", GREY, 2);
        return;
    }
    channel_name(v->cfg.slot[j].mhz, name, sizeof(name));
    snprintf(line, sizeof(line), "%s %u", name, v->cfg.slot[j].mhz);
    header_right(line, pilot[j]);
    uint8_t r = v->st.slot[j].rssi;
    if (pc.calibrated) {
        /* Gauge over 1 mW .. 1 W (0-30 dBm). */
        float dbm = power_dbm(r);
        gauge(160, 150, 100, dbm / 30.0f, pilot[j], CARD);
        float mw = power_mw(dbm);
        snprintf(line, sizeof(line), mw >= 10 ? "%.0f MW" : "%.1f MW", (double)mw);
        gfx_text(160 - gfx_text_width(line, 4) / 2, 104, line, WHITE, 4);
        snprintf(line, sizeof(line), "%.1f DBM", (double)dbm);
        gfx_text(160 - gfx_text_width(line, 2) / 2, 140, line, GREY, 2);
    } else {
        gauge(160, 150, 100, r / 255.0f, pilot[j], CARD);
        snprintf(line, sizeof(line), "%.1f", (double)dbfs_of(r));
        gfx_text(160 - gfx_text_width(line, 4) / 2, 104, line, WHITE, 4);
        gfx_text(160 - gfx_text_width("DBFS", 2) / 2, 140, "DBFS", GREY, 2);
    }
}

/* ---- Radio test (milestone 2): one channel's level and spectrum ---- */

static void paint_radio_test(void *ctx) {
    const ui_radio_status_t *r = ctx;
    char line[40];
    header("RADIO TEST");
    if (app_radio_user() != APP_MODE_TEST) {
        gfx_text(10, 60, "SEND MODE TEST TO START", GREY, 2);
        return;
    }
    if (!r->ok) {
        gfx_text(10, 40, r->error[0] ? r->error : "STARTING...", WARN, 2);
        return;
    }
    snprintf(line, sizeof(line), "%u MHZ", r->mhz);
    header_right(line, ACCENT);
    snprintf(line, sizeof(line), "%.1f", (double)r->channel_dbfs);
    gfx_text(10, 34, line, WHITE, 4);
    gfx_text(10, 66, "DBFS IN +-5 MHZ", GREY, 1);
    snprintf(line, sizeof(line), "ALL %.1f  %u US", (double)r->total_dbfs, (unsigned)r->capture_us);
    gfx_text(DISPLAY_W - 10 - gfx_text_width(line, 1), 66, line, GREY, 1);

    /* Spectrum bars: -90 dBFS at the bottom, -10 at the top. */
    const int x0 = 10, y0 = 80, h = 82, w = (DISPLAY_W - 20) / UI_SPECTRUM_BARS;
    gfx_fill(x0, y0, w * UI_SPECTRUM_BARS, h, CARD);
    for (int k = 0; k < UI_SPECTRUM_BARS; k++) {
        float val = (r->bars[k] + 90.0f) / 80.0f;
        if (val < 0) val = 0;
        if (val > 1) val = 1;
        int bh = (int)(val * h);
        gfx_fill(x0 + k * w, y0 + h - bh, w - 1, bh, k == UI_SPECTRUM_BARS / 2 ? WARN : ACCENT);
    }
}

static const display_paint_fn painters[SCREEN_COUNT] = {
    paint_race,     paint_signal,      paint_signal_trace, paint_spectrum,   paint_channels,
    paint_settings, paint_power_table, paint_power_gauge,  paint_radio_test,
};

static void ui_task(void *arg) {
    static view_t view;
    static ui_radio_status_t snapshot;
    for (;;) {
        node_get_status(&view.st);
        node_get_cfg(&view.cfg);
        view.now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        uint32_t rh = rh_last_command_ms();
        view.rh_connected = rh && view.now_ms - rh < 3000;
        view.follow = follow_slot(&view);
        trace_add(&view.st);
        screen_t s = current;
        if (s == SCREEN_RADIO_TEST) {
            taskENTER_CRITICAL(&status_mux);
            snapshot = radio_status;
            taskEXIT_CRITICAL(&status_mux);
            display_frame(BG, paint_radio_test, &snapshot);
        } else {
            display_frame(BG, painters[s], &view);
        }
        vTaskDelay(pdMS_TO_TICKS(REFRESH_MS));
    }
}

esp_err_t ui_start(void) {
    trace = calloc(NODE_SLOTS, TRACE_W);
    sweep_copy = malloc(SCAN_POINTS * sizeof(float));
    /* Low priority: the radio's timing matters more than the screen's. */
    return xTaskCreate(ui_task, "ui", 4096, NULL, 2, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
