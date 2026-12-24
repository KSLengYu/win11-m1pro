/* SPDX-License-Identifier: MIT */
#ifndef NTASI_APPLE_MIC_DSP_CORE_H
#define NTASI_APPLE_MIC_DSP_CORE_H

/*
 * 3-microphone adaptive MVDR beamformer + spatial-coherence-gated
 * Ephraim-Malah MMSE-LSA noise suppressor + speech-gated AGC + soft limiter.
 *
 * Pure C11, zero Windows headers, zero heap allocations in process path.
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NTASI_MIC_DSP_MAX_CHANNELS   3u
#define NTASI_MIC_DSP_FFT_SIZE       512u
#define NTASI_MIC_DSP_HOP_SIZE       256u
#define NTASI_MIC_DSP_BINS           257u
#define NTASI_MIC_DSP_SAMPLE_RATE    48000u
#define NTASI_MIC_DSP_MINSTAT_WINS   6u
#define NTASI_MIC_DSP_MINSTAT_HOPS   32u
#define NTASI_MIC_DSP_ENV_HIST_LEN   32u

enum ntasi_mic_dsp_mode {
    NTASI_MIC_DSP_MODE_OFF           = 0,
    NTASI_MIC_DSP_MODE_BALANCED      = 1,
    NTASI_MIC_DSP_MODE_STRONG        = 2,
    NTASI_MIC_DSP_MODE_BEAMFORM_ONLY = 3,
};

struct ntasi_mic_dsp_config {
    uint32_t mode;
    bool     beamforming_enabled;
    bool     noise_suppression_enabled;
    bool     agc_enabled;
    bool     hpf_enabled;
    float    ns_floor_db; /* 0.0f => mode default (-18 dB balanced, -26 dB strong) */
};

struct ntasi_mic_dsp_telemetry {
    uint64_t frames_processed;
    float    input_rms_db[NTASI_MIC_DSP_MAX_CHANNELS];
    float    output_rms_db;
    float    noise_floor_db;
    float    avg_gain_reduction_db;
    float    spatial_coherence;
    float    agc_gain_db;
    uint32_t voice_active;
};

struct ntasi_mic_dsp_biquad {
    float b0, b1, b2;
    float a1, a2;
    float z1, z2;
};

/* Compact 3x3 Hermitian matrix: 3 real diagonals + 3 complex upper off-diagonals. */
struct ntasi_mic_dsp_herm3 {
    float d0, d1, d2;
    float r01_re, r01_im;
    float r02_re, r02_im;
    float r12_re, r12_im;
};

struct ntasi_mic_dsp {
    uint32_t sample_rate;
    uint32_t in_channels;
    uint32_t hop_count;
    uint32_t in_pos;
    uint32_t out_read_pos;
    uint32_t out_avail;

    struct ntasi_mic_dsp_config cfg;
    struct ntasi_mic_dsp_biquad hpf[NTASI_MIC_DSP_MAX_CHANNELS];

    /* Precomputed STFT tables */
    float    window[NTASI_MIC_DSP_FFT_SIZE];
    float    twiddle_re[NTASI_MIC_DSP_FFT_SIZE / 2u];
    float    twiddle_im[NTASI_MIC_DSP_FFT_SIZE / 2u];
    uint16_t bitrev[NTASI_MIC_DSP_FFT_SIZE];

    /* Framing buffers */
    float in_buf[NTASI_MIC_DSP_MAX_CHANNELS][NTASI_MIC_DSP_FFT_SIZE];
    float ola_tail[NTASI_MIC_DSP_HOP_SIZE];
    float out_queue[NTASI_MIC_DSP_HOP_SIZE];

    /* Scratch FFT arrays (zero malloc) */
    float fft_re[NTASI_MIC_DSP_MAX_CHANNELS][NTASI_MIC_DSP_FFT_SIZE];
    float fft_im[NTASI_MIC_DSP_MAX_CHANNELS][NTASI_MIC_DSP_FFT_SIZE];
    float spec_re[NTASI_MIC_DSP_FFT_SIZE];
    float spec_im[NTASI_MIC_DSP_FFT_SIZE];

    /* Slow per-channel RMS balancing */
    float ch_pwr_ema[NTASI_MIC_DSP_MAX_CHANNELS];
    float ch_bal_gain[NTASI_MIC_DSP_MAX_CHANNELS];

    /* Adaptive MVDR state (3-mic only) */
    struct ntasi_mic_dsp_herm3 rnn[NTASI_MIC_DSP_BINS];
    struct ntasi_mic_dsp_herm3 rxx[NTASI_MIC_DSP_BINS];
    float steer_re[NTASI_MIC_DSP_BINS][NTASI_MIC_DSP_MAX_CHANNELS];
    float steer_im[NTASI_MIC_DSP_BINS][NTASI_MIC_DSP_MAX_CHANNELS];

    /* Dedicated noise suppressor (MMSE-LSA + min-statistics) */
    float    p_smooth[NTASI_MIC_DSP_BINS];
    float    noise_psd[NTASI_MIC_DSP_BINS];
    float    minstat_cur[NTASI_MIC_DSP_BINS];
    float    minstat_hist[NTASI_MIC_DSP_MINSTAT_WINS][NTASI_MIC_DSP_BINS];
    uint32_t minstat_win_idx;
    uint32_t minstat_hop_idx;
    float    prev_gain[NTASI_MIC_DSP_BINS];
    float    prev_gamma[NTASI_MIC_DSP_BINS];
    float    gain_buf[NTASI_MIC_DSP_BINS];

    /* Speech-gated AGC, VAD onset confirmation & modulation tracker */
    float    agc_gain;
    uint32_t vad_onset_hops;
    float    sig_fast_pwr;
    float    env_hist_db[NTASI_MIC_DSP_ENV_HIST_LEN];
    uint32_t env_hist_pos;
    uint32_t env_hist_count;
    uint32_t steady_hops;

    /* Live telemetry */
    struct ntasi_mic_dsp_telemetry telemetry;
};

void     ntasi_mic_dsp_default_config(struct ntasi_mic_dsp_config *cfg);
void     ntasi_mic_dsp_init(struct ntasi_mic_dsp *dsp, uint32_t sample_rate,
                            uint32_t in_channels);
void     ntasi_mic_dsp_reset(struct ntasi_mic_dsp *dsp);
void     ntasi_mic_dsp_set_config(struct ntasi_mic_dsp *dsp,
                                  const struct ntasi_mic_dsp_config *cfg);
void     ntasi_mic_dsp_process(struct ntasi_mic_dsp *dsp,
                               const float *in_interleaved, uint32_t in_channels,
                               float *out_interleaved, uint32_t out_channels,
                               uint32_t frames);
void     ntasi_mic_dsp_get_telemetry(const struct ntasi_mic_dsp *dsp,
                                     struct ntasi_mic_dsp_telemetry *out);
uint32_t ntasi_mic_dsp_latency_frames(void);

#ifdef __cplusplus
}
#endif

#endif /* NTASI_APPLE_MIC_DSP_CORE_H */
