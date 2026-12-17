/* Signal measurements on raw radio samples. GPL-3.0. */
#pragma once
#include <stdint.h>

#define DSP_FFT_MAX 1024

/* Power of all n samples after removing their mean (DC), in dB relative to a
 * full-scale sine (I and Q at +-512). */
float dsp_power_dbfs(const uint32_t *words, unsigned n);

/* Averaged power spectrum of n samples in frames of nfft points (power of two,
 * <= DSP_FFT_MAX), Hann window, no overlap. out[nfft] gets dBFS per bin,
 * ordered from -rate/2 to +rate/2 (bin nfft/2 is the tuned frequency).
 * Returns the number of frames averaged. */
unsigned dsp_spectrum(const uint32_t *words, unsigned n, unsigned nfft, float *out);

/* Total power of the bins within half_width_hz of offset_hz from the tuned
 * frequency, from a dsp_spectrum result, in dBFS. The bin at the tuned
 * frequency and the one either side are skipped (the receiver's leftover DC
 * and its window skirt). */
float dsp_band_dbfs(const float *spectrum, unsigned nfft, uint32_t rate_hz, int32_t offset_hz,
                    uint32_t half_width_hz);
