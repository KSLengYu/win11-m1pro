/* SPDX-License-Identifier: MIT */
#ifndef NTASI_APPLE_MCA_DSP_CORE_H
#define NTASI_APPLE_MCA_DSP_CORE_H

/*
 * Pure C11 integer fixed-point 2-way Linkwitz-Riley crossover, subsonic HPF,
 * symmetric FIR filter, and peak/excursion limiter for 6-speaker MacBook Pro
 * (J316s / J414s) output at 48 kHz.
 *
 * No MMIO, no WDK dependency, zero float/double (safe at DISPATCH_LEVEL).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NTASI_MCA_DSP_CHANNELS       2u
#define NTASI_MCA_DSP_OUT_CHANNELS   6u
#define NTASI_MCA_DSP_SAMPLE_RATE    48000u
#define NTASI_MCA_DSP_MAX_FIR_TAPS   63u

/* Q2.30 biquad coefficient representation (1.0 == 2^30). */
#define NTASI_MCA_DSP_Q30_ONE        ((int32_t)0x40000000)

/* Q1.31 FIR tap representation (1.0 == 0x7FFFFFFF). */
#define NTASI_MCA_DSP_Q31_ONE        ((int32_t)0x7FFFFFFF)

/* Maximum allowed L1 norm of a provisioned FIR filter (2.0 * Q31_ONE). */
#define NTASI_MCA_DSP_FIR_MAX_L1     ((uint64_t)0xFFFFFFFEu)

enum ntasi_mca_dsp_status {
    NTASI_MCA_DSP_OK = 0,
    NTASI_MCA_DSP_ERR_ARGUMENT = -1,
    NTASI_MCA_DSP_ERR_RATE = -2,
    NTASI_MCA_DSP_ERR_CAPACITY = -3,
    NTASI_MCA_DSP_ERR_FIR = -4,
};

struct ntasi_mca_dsp_biquad_coef {
    int32_t b0; /* Q2.30 */
    int32_t b1; /* Q2.30 */
    int32_t b2; /* Q2.30 */
    int32_t a1; /* Q2.30 */
    int32_t a2; /* Q2.30 */
};

struct ntasi_mca_dsp_biquad_state {
    int64_t z1; /* Q1.47 (sample << 16) */
    int64_t z2; /* Q1.47 */
};

struct ntasi_mca_dsp_fir_state {
    int32_t  taps[NTASI_MCA_DSP_MAX_FIR_TAPS]; /* Q1.31 */
    uint32_t len;
    int32_t  hist[NTASI_MCA_DSP_MAX_FIR_TAPS];
    uint32_t pos;
};

struct ntasi_mca_dsp_limiter {
    int32_t ceiling;      /* linear peak ceiling in int32 domain */
    int32_t att_alpha;    /* Q2.30 (~0.5 ms attack at 48 kHz) */
    int32_t rel_alpha;    /* Q2.30 (~50 ms release at 48 kHz) */
    int32_t gain_q30;     /* current smoothed linear gain (<= Q30_ONE) */
};

struct ntasi_mca_dsp_chan {
    /* Woofer: BW4 45 Hz subsonic HPF + LR4 1000 Hz LPF + FIR + limiter */
    struct ntasi_mca_dsp_biquad_state sub_hpf[2];
    struct ntasi_mca_dsp_biquad_state lpf[2];
    struct ntasi_mca_dsp_fir_state    woofer_fir;
    struct ntasi_mca_dsp_limiter      woofer_lim;

    /* Tweeter: LR4 1000 Hz HPF + FIR + limiter */
    struct ntasi_mca_dsp_biquad_state hpf[2];
    struct ntasi_mca_dsp_fir_state    tweeter_fir;
    struct ntasi_mca_dsp_limiter      tweeter_lim;
};

struct ntasi_mca_dsp_state {
    uint32_t sample_rate;
    bool     initialised;
    struct ntasi_mca_dsp_chan ch[NTASI_MCA_DSP_CHANNELS];
};

int  ntasi_mca_dsp_init(struct ntasi_mca_dsp_state *st, uint32_t sample_rate);
void ntasi_mca_dsp_reset(struct ntasi_mca_dsp_state *st);

/*
 * Provision Q1.31 FIR taps for woofer (`is_tweeter == false`) or tweeter
 * (`is_tweeter == true`) on both L/R channels.  Rejects invalid length or
 * taps whose L1 norm exceeds 2.0 (NTASI_MCA_DSP_FIR_MAX_L1).
 */
int  ntasi_mca_dsp_set_fir(struct ntasi_mca_dsp_state *st, bool is_tweeter,
                           const int32_t *taps_q31, uint32_t tap_count);

/*
 * Process `frames` interleaved stereo int32_t frames into 6-channel speaker
 * slots: LW1=0, RW1=1, LT=2, RT=3, LW2=4, RW2=5.
 * `out_capacity` is measured in int32_t samples (>= frames * 6).
 */
int  ntasi_mca_dsp_process_stereo_to_6ch(struct ntasi_mca_dsp_state *st,
                                         const int32_t *in, size_t frames,
                                         int32_t *out, size_t out_capacity);

#endif /* NTASI_APPLE_MCA_DSP_CORE_H */
