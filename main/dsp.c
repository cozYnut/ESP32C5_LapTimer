/* Signal measurements on raw radio samples. GPL-3.0. */
#include "dsp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "radio.h"

#define FULL_SCALE_POWER (512.0f * 512.0f)

float dsp_power_dbfs(const uint32_t *words, unsigned n) {
    if (!n) return -200.0f;
    /* Whole numbers only: the C5 has no FPU, and the float version of this
     * loop cost ~3 ms a hop. Power less the mean: (sum x^2 - (sum x)^2 / n) / n. */
    int32_t si = 0, sq = 0;
    int64_t ss = 0;
    for (unsigned j = 0; j < n; j++) {
        int32_t i = radio_word_i(words[j]), q = radio_word_q(words[j]);
        si += i;
        sq += q;
        ss += i * i + q * q; /* < 2^19 per sample */
    }
    int64_t ac = ss - ((int64_t)si * si + (int64_t)sq * sq) / n;
    if (ac <= 0) return -200.0f;
    float p = (float)ac / ((float)n * FULL_SCALE_POWER);
    return 10.0f * log10f(p);
}

/* In-place radix-2 complex FFT on interleaved re/im floats. */
static void fft(float *x, unsigned n) {
    for (unsigned i = 1, j = 0; i < n; i++) {
        unsigned bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j |= bit;
        if (i < j) {
            float tr = x[2 * i], ti = x[2 * i + 1];
            x[2 * i] = x[2 * j];
            x[2 * i + 1] = x[2 * j + 1];
            x[2 * j] = tr;
            x[2 * j + 1] = ti;
        }
    }
    for (unsigned len = 2; len <= n; len <<= 1) {
        float ang = -2.0f * (float)M_PI / len;
        float wr = cosf(ang), wi = sinf(ang);
        for (unsigned s = 0; s < n; s += len) {
            float cr = 1.0f, ci = 0.0f;
            for (unsigned k = 0; k < len / 2; k++) {
                unsigned a = s + k, b = a + len / 2;
                float br = x[2 * b] * cr - x[2 * b + 1] * ci;
                float bi = x[2 * b] * ci + x[2 * b + 1] * cr;
                x[2 * b] = x[2 * a] - br;
                x[2 * b + 1] = x[2 * a + 1] - bi;
                x[2 * a] += br;
                x[2 * a + 1] += bi;
                float t = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = t;
            }
        }
    }
}

/* On the heap, not in .bss: static RAM must stay below the radio's dump
 * bank at 0x40820000 and there is little room left under it. */
static float *frame_buf; /* 2 * DSP_FFT_MAX */
static float *window;    /* DSP_FFT_MAX */
static unsigned window_n;

unsigned dsp_spectrum(const uint32_t *words, unsigned n, unsigned nfft, float *out) {
    if (nfft < 8 || nfft > DSP_FFT_MAX || (nfft & (nfft - 1)) || n < nfft) return 0;
    if (!frame_buf) {
        frame_buf = malloc(2 * DSP_FFT_MAX * sizeof(float));
        window = malloc(DSP_FFT_MAX * sizeof(float));
        if (!frame_buf || !window) {
            free(frame_buf);
            free(window);
            frame_buf = window = NULL;
            return 0;
        }
    }
    if (window_n != nfft) {
        for (unsigned j = 0; j < nfft; j++) window[j] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * j / nfft);
        window_n = nfft;
    }
    float wsum = 0;
    for (unsigned j = 0; j < nfft; j++) wsum += window[j] * window[j];
    memset(out, 0, nfft * sizeof(float));
    unsigned frames = n / nfft;
    for (unsigned f = 0; f < frames; f++) {
        const uint32_t *w = words + f * nfft;
        /* Take the frame's mean (the receiver's leftover DC) out before the
         * window: windowed, it spreads into the bins either side of DC. */
        int32_t si = 0, sq = 0;
        for (unsigned j = 0; j < nfft; j++) {
            si += radio_word_i(w[j]);
            sq += radio_word_q(w[j]);
        }
        float mi = (float)si / nfft, mq = (float)sq / nfft;
        for (unsigned j = 0; j < nfft; j++) {
            frame_buf[2 * j] = (radio_word_i(w[j]) - mi) * window[j];
            /* Q negated: the C5's samples come out with the spectrum
             * mirrored (board test: a VTX 9 MHz above the tuned frequency
             * showed 9 MHz below it), so conjugate to put it right. */
            frame_buf[2 * j + 1] = -(radio_word_q(w[j]) - mq) * window[j];
        }
        fft(frame_buf, nfft);
        for (unsigned k = 0; k < nfft; k++) {
            unsigned dst = (k + nfft / 2) % nfft; /* put DC in the middle */
            out[dst] += frame_buf[2 * k] * frame_buf[2 * k] + frame_buf[2 * k + 1] * frame_buf[2 * k + 1];
        }
    }
    /* Scale so a bin's value is that bin's share of the sample power. */
    float scale = 1.0f / (frames * wsum * nfft * FULL_SCALE_POWER);
    for (unsigned k = 0; k < nfft; k++) {
        float p = out[k] * scale;
        out[k] = p > 1e-20f ? 10.0f * log10f(p) : -200.0f;
    }
    return frames;
}

float dsp_band_dbfs(const float *spectrum, unsigned nfft, uint32_t rate_hz, int32_t offset_hz,
                    uint32_t half_width_hz) {
    float bin_hz = (float)rate_hz / nfft;
    int lo = (int)lroundf((offset_hz - (int32_t)half_width_hz) / bin_hz) + (int)nfft / 2;
    int hi = (int)lroundf((offset_hz + (int32_t)half_width_hz) / bin_hz) + (int)nfft / 2;
    if (lo < 0) lo = 0;
    if (hi > (int)nfft - 1) hi = nfft - 1;
    double acc = 0;
    for (int k = lo; k <= hi; k++) {
        if (abs(k - (int)nfft / 2) <= 1) continue; /* DC and its window skirt */
        acc += powf(10.0f, spectrum[k] / 10.0f);
    }
    return acc > 1e-20 ? 10.0f * log10f((float)acc) : -200.0f;
}
