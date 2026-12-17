/* Signal recognition. GPL-3.0. See recog.h. */
#include "recog.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dsp.h"
#include "esp_timer.h"
#include "radio.h"
#include "scanner.h"

/* A block is where the sweep stands this far above the band's noise floor. */
#define BLOCK_ABOVE_DB 10.0f
/* Captures for the dwell: 512 samples at 20 MS/s (26 us, +-10 MHz). */
#define DWELL_N 512
#define DWELL_RATE RADIO_RATE_20M
#define DWELL_MAX 2000
/* On/off timeline resolution for the period search. */
#define BIN_US 250

static int cmp_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

/* ---- Shape: blocks in the sweep ---- */

unsigned recog_find_blocks(const float *sweep, recog_block_t *out, unsigned max) {
    static float sorted[SCAN_POINTS];
    memcpy(sorted, sweep, sizeof(sorted));
    qsort(sorted, SCAN_POINTS, sizeof(float), cmp_float);
    float floor_db = sorted[SCAN_POINTS / 4]; /* most of the band is empty */
    float on = floor_db + BLOCK_ABOVE_DB;

    unsigned n = 0;
    for (int k = 0; k < SCAN_POINTS;) {
        if (sweep[k] < on) {
            k++;
            continue;
        }
        int a = k;
        while (k < SCAN_POINTS && sweep[k] >= on) k++;
        int b = k - 1; /* a..b above the threshold */
        float peak = -200;
        int pk = a;
        for (int i = a; i <= b; i++)
            if (sweep[i] > peak) peak = sweep[i], pk = i;
        /* Width at -10 dB from the top, and how flat that top is. */
        int lo = pk, hi = pk;
        /* A dip of one or two points (a step edge) doesn't end it. */
        for (;;) {
            if (lo > a && sweep[lo - 1] >= peak - 10) lo--;
            else if (lo > a + 1 && sweep[lo - 2] >= peak - 10) lo -= 2;
            else if (lo > a + 2 && sweep[lo - 3] >= peak - 10) lo -= 3;
            else break;
        }
        for (;;) {
            if (hi < b && sweep[hi + 1] >= peak - 10) hi++;
            else if (hi < b - 1 && sweep[hi + 2] >= peak - 10) hi += 2;
            else if (hi < b - 2 && sweep[hi + 3] >= peak - 10) hi += 3;
            else break;
        }
        double sum = 0;
        for (int i = lo; i <= hi; i++) sum += sweep[i];
        float mean = (float)(sum / (hi - lo + 1));
        recog_block_t blk = {
            .lo_mhz = SCAN_START_MHZ + lo,
            .hi_mhz = SCAN_START_MHZ + hi,
            .centre_mhz = SCAN_START_MHZ + (lo + hi) / 2,
            .peak_dbfs = peak,
            .top_spread_db = peak - mean,
        };
        /* Keep the strongest max blocks. */
        unsigned at = n;
        while (at > 0 && out[at - 1].peak_dbfs < peak) at--;
        if (at < max) {
            unsigned last = n < max ? n : max - 1;
            memmove(&out[at + 1], &out[at], (last - at) * sizeof(*out));
            out[at] = blk;
            if (n < max) n++;
        }
    }
    return n;
}

/* ---- Timing: dwell ---- */

bool recog_dwell(unsigned mhz, unsigned ms, float quiet_dbfs, recog_dwell_t *d) {
    memset(d, 0, sizeof(*d));
    /* 12 KB in two pieces (the first board test had a 15 KB largest block
     * with the scanner running): times in us, powers in 0.1 dB. */
    uint32_t *t = malloc(DWELL_MAX * sizeof(uint32_t));
    int16_t *p = malloc(DWELL_MAX * sizeof(int16_t));
    bool ok = false;
    if (!t || !p || radio_tune(mhz, false) != ESP_OK) goto done;

    int64_t start = esp_timer_get_time(), end = start + (int64_t)ms * 1000;
    unsigned n = 0;
    while (n < DWELL_MAX && esp_timer_get_time() < end) {
        const uint32_t *words;
        int64_t now = esp_timer_get_time();
        if (radio_capture(DWELL_N, DWELL_RATE, &words, NULL) != ESP_OK) continue;
        t[n] = (uint32_t)(now - start);
        float db = dsp_power_dbfs(words, DWELL_N);
        p[n] = (int16_t)(db < -300.0f ? -3000 : (int)lroundf(db * 10.0f));
        n++;
    }
    if (n < 20) goto done;
    d->samples = n;
    d->span_ms = t[n - 1] / 1000.0f;
    d->gap_us = (float)t[n - 1] / (n - 1);

    /* "On" means 6 dB over the receiver's own noise: quiet_dbfs, measured
     * the same way on an empty frequency. Without it, the quietest tenth of
     * the dwell stands in (which can't tell always-on from always-off). */
    /* The quietest tenth, from a histogram in 0.5 dB steps (-150..0 dBFS). */
    uint16_t hist[300] = {0};
    for (unsigned i = 0; i < n; i++) {
        int b = (p[i] + 1500) / 5;
        hist[b < 0 ? 0 : b > 299 ? 299 : b]++;
    }
    unsigned below = 0, b = 0;
    while (b < 299 && below + hist[b] <= n / 10) below += hist[b++];
    float floor_db = b * 0.5f - 150.0f;
    d->noise_dbfs = floor_db;
    int16_t on = (int16_t)lroundf(((isnan(quiet_dbfs) ? floor_db : quiet_dbfs) + 6.0f) * 10.0f);

    unsigned on_count = 0;
    bool prev = false;
    for (unsigned i = 0; i < n; i++) {
        bool is_on = p[i] >= on;
        on_count += is_on;
        if (is_on && !prev) d->bursts++;
        prev = is_on;
    }
    d->duty = (float)on_count / n;

    /* Period search: an on/off timeline in BIN_US bins (bins with no
     * capture are left out), compared with itself shifted 1.5-12 ms. */
    unsigned bins = (unsigned)(t[n - 1] / BIN_US) + 1;
    int8_t *tl = malloc(bins); /* -1 off, 1 on, 0 no data */
    if (tl && d->duty > 0.02f && d->duty < 0.98f) {
        memset(tl, 0, bins);
        for (unsigned i = 0; i < n; i++) tl[t[i] / BIN_US] = p[i] >= on ? 1 : -1;
        float best = 0, score_at[12000 / BIN_US + 1] = {0};
        unsigned best_lag = 0;
        for (unsigned lag = 1500 / BIN_US; lag <= 12000 / BIN_US && lag < bins / 2; lag++) {
            int agree = 0, both = 0;
            for (unsigned i = 0; i + lag < bins; i++) {
                if (!tl[i] || !tl[i + lag]) continue;
                both++;
                agree += tl[i] == tl[i + lag];
            }
            if (both < 40) continue;
            /* 0 for chance agreement, 1 for perfect repetition. */
            float pa = (float)agree / both, chance = d->duty * d->duty + (1 - d->duty) * (1 - d->duty);
            float score = (pa - chance) / (1 - chance + 1e-6f);
            score_at[lag] = score;
            if (score > best) best = score;
        }
        /* The shortest period that repeats about as well as the best one
         * (twice the frame repeats just as well). */
        for (unsigned lag = 1500 / BIN_US; lag <= 12000 / BIN_US && lag < bins / 2; lag++)
            if (score_at[lag] >= 0.85f * best) {
                best_lag = lag;
                break;
            }
        d->frame_score = best;
        d->frame_ms = best > 0.3f ? best_lag * BIN_US / 1000.0f : 0;
    }
    free(tl);
    ok = true;
done:
    free(t);
    free(p);
    return ok;
}

float recog_quiet_level(const float *sweep) {
    /* The centre of the quietest 20 MHz of the sweep. */
    float best = 1e9f;
    int at = 0;
    for (int k = 0; k + 20 <= SCAN_POINTS; k++) {
        float sum = 0;
        for (int i = 0; i < 20; i++) sum += sweep[k + i];
        if (sum < best) best = sum, at = k + 10;
    }
    const uint32_t *words;
    float acc = 0;
    int n = 0;
    if (radio_tune(SCAN_START_MHZ + at, false) != ESP_OK) return NAN;
    for (int i = 0; i < 16; i++)
        if (radio_capture(DWELL_N, DWELL_RATE, &words, NULL) == ESP_OK) {
            acc += powf(10.0f, dsp_power_dbfs(words, DWELL_N) / 10.0f);
            n++;
        }
    return n ? 10.0f * log10f(acc / n) : NAN;
}

/* ---- Deciding ---- */

static bool near_any(unsigned mhz, const uint16_t *list, unsigned n, unsigned within) {
    for (unsigned i = 0; i < n; i++)
        if ((unsigned)abs((int)mhz - (int)list[i]) <= within) return true;
    return false;
}

/* 5 GHz Wi-Fi channel centres in our band (channels 132-177). */
static int wifi_channel(unsigned mhz) {
    static const uint8_t ch[] = {132, 136, 140, 144, 149, 153, 157, 161, 165, 169, 173, 177};
    for (unsigned i = 0; i < sizeof(ch); i++)
        if ((unsigned)abs((int)mhz - (int)(5000 + 5 * ch[i])) <= 2) return ch[i];
    return 0;
}

/* Where HDZero puts its channels: Raceband R1-R8, F2, F4. */
static const uint16_t hdzero[] = {5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917, 5760, 5800};

signal_kind_t recog_classify(const recog_block_t *b, const recog_dwell_t *d) {
    unsigned width = b->hi_mhz - b->lo_mhz + 1;
    bool has_dwell = d && d->samples;
    /* DJI: comes and goes in a 2.5 ms frame. */
    if (has_dwell && d->frame_ms >= 2.0f && d->frame_ms <= 3.0f && width >= 8) return SIG_DJI;
    /* Wi-Fi: ~18-20 MHz on a Wi-Fi channel, sent in bursts. */
    if (width >= 14 && width <= 22 && wifi_channel(b->centre_mhz) && has_dwell && d->duty < 0.9f)
        return d->duty < 0.05f ? SIG_WIFI_IDLE : SIG_WIFI_BUSY;
    if (has_dwell && d->duty <= 0.9f) return SIG_UNKNOWN;
    /* Always on: width tells video kinds apart (board test, 2026-12-17:
     * analog FM in one short capture 1-6 MHz, mostly 1-2; HDZero 10-25,
     * mostly 23-25). The top's flatness didn't: HDZero's spread was
     * 2.1-5.1 dB, the same as analog's. */
    if (width < 10) return SIG_ANALOG;
    if (width >= 10 && width <= 31 && near_any(b->centre_mhz, hdzero, sizeof(hdzero) / 2, 3)) return SIG_HDZERO;
    if (width <= 31) return SIG_DIGITAL;
    return SIG_UNKNOWN;
}

const char *recog_name(signal_kind_t k) {
    static const char *const names[] = {"?", "ANALOG", "DJI", "HDZERO", "DIGITAL", "WIFI", "WIFI IDLE"};
    return k <= SIG_WIFI_IDLE ? names[k] : "?";
}

/* Band-channel name if mhz is within 3 MHz of one, else "". */
static void nearest_channel(unsigned mhz, char *out, unsigned n, bool raceband_first) {
    static const char bands[] = "RABEF";
    /* HDZero sits on Raceband (and F2, F4): a block cut short at a step edge
     * can centre a few MHz off, so for HDZero take the nearest R channel
     * within 6 MHz before any other band. */
    if (raceband_first) {
        static const uint16_t r[8] = {5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917};
        for (unsigned c = 0; c < 8; c++)
            if ((unsigned)abs((int)mhz - (int)r[c]) <= 6) {
                snprintf(out, n, "R%u", c + 1);
                return;
            }
    }
    static const uint16_t f[5][8] = {
        {5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917}, {5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725},
        {5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866}, {5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945},
        {5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880},
    };
    out[0] = 0;
    for (unsigned b = 0; b < 5; b++)
        for (unsigned c = 0; c < 8; c++)
            if ((unsigned)abs((int)mhz - (int)f[b][c]) <= 3) {
                snprintf(out, n, "%c%u", bands[b], c + 1);
                return;
            }
}

void recog_label(const recog_result_t *r, char *out, unsigned n) {
    char ch[8];
    switch (r->kind) {
    case SIG_WIFI_BUSY:
    case SIG_WIFI_IDLE:
        snprintf(out, n, "WIFI %d%s", wifi_channel(r->block.centre_mhz), r->kind == SIG_WIFI_IDLE ? " IDLE" : "");
        break;
    case SIG_ANALOG:
    case SIG_HDZERO:
        nearest_channel(r->block.centre_mhz, ch, sizeof(ch), r->kind == SIG_HDZERO);
        snprintf(out, n, "%s%s%s", recog_name(r->kind), ch[0] ? " " : "", ch);
        break;
    default: snprintf(out, n, "%s", recog_name(r->kind)); break;
    }
}
