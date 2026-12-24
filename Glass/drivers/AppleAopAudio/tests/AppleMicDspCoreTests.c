/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../apo/AppleMicDspCore.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static float prng_uni(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return ((float)(x & 0x00FFFFFFu) / (float)0x00800000u) - 1.0f;
}

static float prng_rms(uint32_t *state, float target_rms)
{
    /* Uniform(-1, 1) has RMS = 1/sqrt(3) -> scale by sqrt(3). */
    return prng_uni(state) * (target_rms * 1.7320508f);
}

static float compute_rms(const float *buf, uint32_t stride, uint32_t start, uint32_t count)
{
    double acc = 0.0;
    for (uint32_t i = 0u; i < count; i++) {
        float s = buf[(size_t)(start + i) * stride];
        assert(isfinite(s));
        acc += (double)s * (double)s;
    }
    return (float)sqrt(acc / (double)count);
}

static float goertzel_power(const float *buf, uint32_t stride, uint32_t start,
                            uint32_t count, float freq_hz, float fs_hz)
{
    double omega = 2.0 * M_PI * (double)freq_hz / (double)fs_hz;
    double coeff = 2.0 * cos(omega);
    double s1 = 0.0, s2 = 0.0;
    for (uint32_t i = 0u; i < count; i++) {
        double x = (double)buf[(size_t)(start + i) * stride];
        double s0 = x + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    double p = s1 * s1 + s2 * s2 - coeff * s1 * s2;
    if (p < 0.0) p = 0.0;
    return (float)(p / ((double)count * (double)count));
}

static void test_unity_gain_and_chunking(void)
{
    const uint32_t total = 9600u;
    float *in = (float *)calloc((size_t)total * 3u, sizeof(float));
    float *out = (float *)calloc((size_t)total * 2u, sizeof(float));
    struct ntasi_mic_dsp *dsp = (struct ntasi_mic_dsp *)calloc(1u, sizeof(*dsp));
    assert(in && out && dsp);

    for (uint32_t i = 0u; i < total; i++) {
        float s = 0.25f * sinf((float)(2.0 * M_PI * 1000.0 * (double)i / 48000.0));
        in[(size_t)i * 3u + 0u] = s;
        in[(size_t)i * 3u + 1u] = s;
        in[(size_t)i * 3u + 2u] = s;
    }

    ntasi_mic_dsp_init(dsp, 48000u, 3u);
    struct ntasi_mic_dsp_config cfg;
    ntasi_mic_dsp_default_config(&cfg);
    cfg.mode = NTASI_MIC_DSP_MODE_OFF;
    cfg.hpf_enabled = false;
    cfg.agc_enabled = false;
    ntasi_mic_dsp_set_config(dsp, &cfg);

    const uint32_t chunks[] = { 480u, 127u, 256u, 513u, 64u };
    uint32_t pos = 0u, ci = 0u;
    while (pos < total) {
        uint32_t n = chunks[ci++ % 5u];
        if (n > total - pos) n = total - pos;
        ntasi_mic_dsp_process(dsp, in + (size_t)pos * 3u, 3u,
                              out + (size_t)pos * 2u, 2u, n);
        pos += n;
    }

    float rms_out = compute_rms(out, 2u, 2400u, 4800u);
    float rms_exp = 0.25f / sqrtf(2.0f);
    float err_db = 20.0f * log10f(rms_out / rms_exp);
    printf("unity-gain(OFF, mixed chunks): err=%.4f dB (out=%.5f exp=%.5f)\n",
           err_db, rms_out, rms_exp);
    assert(fabsf(err_db) < 0.1f);
    assert(ntasi_mic_dsp_latency_frames() == 256u);

    free(dsp);
    free(out);
    free(in);
}

static void test_hpf_80hz(void)
{
    const uint32_t total = 14400u;
    float *in = (float *)calloc((size_t)total * 3u, sizeof(float));
    float *out = (float *)calloc((size_t)total * 2u, sizeof(float));
    struct ntasi_mic_dsp *dsp = (struct ntasi_mic_dsp *)calloc(1u, sizeof(*dsp));
    assert(in && out && dsp);

    struct ntasi_mic_dsp_config cfg;
    ntasi_mic_dsp_default_config(&cfg);
    cfg.mode = NTASI_MIC_DSP_MODE_OFF;
    cfg.hpf_enabled = true;
    cfg.agc_enabled = false;

    /* 30 Hz attenuation */
    for (uint32_t i = 0u; i < total; i++) {
        float s = 0.25f * sinf((float)(2.0 * M_PI * 30.0 * (double)i / 48000.0));
        in[(size_t)i * 3u + 0u] = s;
        in[(size_t)i * 3u + 1u] = s;
        in[(size_t)i * 3u + 2u] = s;
    }
    ntasi_mic_dsp_init(dsp, 48000u, 3u);
    ntasi_mic_dsp_set_config(dsp, &cfg);
    ntasi_mic_dsp_process(dsp, in, 3u, out, 2u, total);
    float rms30 = compute_rms(out, 2u, 4800u, 8000u);
    float atten30_db = 20.0f * log10f((0.25f / sqrtf(2.0f)) / (rms30 + 1e-9f));

    /* 1 kHz passband */
    for (uint32_t i = 0u; i < total; i++) {
        float s = 0.25f * sinf((float)(2.0 * M_PI * 1000.0 * (double)i / 48000.0));
        in[(size_t)i * 3u + 0u] = s;
        in[(size_t)i * 3u + 1u] = s;
        in[(size_t)i * 3u + 2u] = s;
    }
    ntasi_mic_dsp_reset(dsp);
    ntasi_mic_dsp_set_config(dsp, &cfg);
    ntasi_mic_dsp_process(dsp, in, 3u, out, 2u, total);
    float rms1k = compute_rms(out, 2u, 4800u, 8000u);
    float loss1k_db = 20.0f * log10f((0.25f / sqrtf(2.0f)) / (rms1k + 1e-9f));

    printf("hpf-80Hz: 30Hz atten=%.2f dB, 1kHz loss=%.3f dB\n", atten30_db, loss1k_db);
    assert(atten30_db >= 14.0f);
    assert(fabsf(loss1k_db) < 0.5f);

    free(dsp);
    free(out);
    free(in);
}

static void run_mvdr_case(const char *label, const float gains[3], const int perm[3],
                          float min_null_db, float max_target_err_db)
{
    const uint32_t n_only = 48000u;     /* 1.0 s interferer-only */
    const uint32_t n_both = 24000u;     /* 0.5 s target + interferer */
    const uint32_t total = n_only + n_both;
    float *in = (float *)calloc((size_t)total * 3u, sizeof(float));
    float *out = (float *)calloc((size_t)total * 2u, sizeof(float));
    struct ntasi_mic_dsp *dsp = (struct ntasi_mic_dsp *)calloc(1u, sizeof(*dsp));
    assert(in && out && dsp);

    uint32_t rng = 0x13579BDFu;
    for (uint32_t i = 0u; i < total; i++) {
        float tgt = (i >= n_only)
                        ? 0.15f * sinf((float)(2.0 * M_PI * 1000.0 * (double)i / 48000.0))
                        : 0.0f;
        /* Off-axis 2.2 kHz directional interferer with 3-sample delay per mic. */
        float int0 = 0.30f * sinf((float)(2.0 * M_PI * 2200.0 * (double)i / 48000.0));
        float int1 = 0.30f * sinf((float)(2.0 * M_PI * 2200.0 * (double)((int)i - 3) / 48000.0));
        float int2 = 0.30f * sinf((float)(2.0 * M_PI * 2200.0 * (double)((int)i - 6) / 48000.0));
        float raw[3] = {
            tgt + int0 + prng_rms(&rng, 0.002f),
            tgt + int1 + prng_rms(&rng, 0.002f),
            tgt + int2 + prng_rms(&rng, 0.002f),
        };
        for (uint32_t c = 0u; c < 3u; c++) {
            in[(size_t)i * 3u + c] = raw[perm[c]] * gains[c];
        }
    }

    ntasi_mic_dsp_init(dsp, 48000u, 3u);
    struct ntasi_mic_dsp_config cfg;
    ntasi_mic_dsp_default_config(&cfg);
    cfg.mode = NTASI_MIC_DSP_MODE_BEAMFORM_ONLY;
    cfg.agc_enabled = false;
    ntasi_mic_dsp_set_config(dsp, &cfg);

    for (uint32_t pos = 0u; pos < total; pos += 480u) {
        uint32_t n = (total - pos < 480u) ? (total - pos) : 480u;
        ntasi_mic_dsp_process(dsp, in + (size_t)pos * 3u, 3u,
                              out + (size_t)pos * 2u, 2u, n);
    }

    uint32_t eval_start = n_only + 4800u;
    uint32_t eval_len = 16000u;
    float in_int_p = goertzel_power(in, 3u, eval_start, eval_len, 2200.0f, 48000.0f);
    float out_int_p = goertzel_power(out, 2u, eval_start, eval_len, 2200.0f, 48000.0f);
    float in_tgt_p = goertzel_power(in, 3u, eval_start, eval_len, 1000.0f, 48000.0f);
    float out_tgt_p = goertzel_power(out, 2u, eval_start, eval_len, 1000.0f, 48000.0f);

    float null_db = 10.0f * log10f((in_int_p + 1e-12f) / (out_int_p + 1e-12f));
    float tgt_err_db = 10.0f * log10f((out_tgt_p + 1e-12f) / (in_tgt_p + 1e-12f));

    printf("%s: interferer null=%.2f dB, target delta=%.2f dB\n", label, null_db, tgt_err_db);
    assert(null_db >= min_null_db);
    assert(fabsf(tgt_err_db) <= max_target_err_db);

    free(dsp);
    free(out);
    free(in);
}

static void test_ns_mode(const char *label, uint32_t mode, float min_atten_db)
{
    const uint32_t n1 = 72000u; /* 1.5 s noise-only */
    const uint32_t n2 = 24000u; /* 0.5 s speech + noise */
    const uint32_t n3 = 48000u; /* 1.0 s noise-only */
    const uint32_t total = n1 + n2 + n3;
    float *in = (float *)calloc((size_t)total * 3u, sizeof(float));
    float *out = (float *)calloc((size_t)total * 2u, sizeof(float));
    struct ntasi_mic_dsp *dsp = (struct ntasi_mic_dsp *)calloc(1u, sizeof(*dsp));
    assert(in && out && dsp);

    uint32_t rng = 0x2468ACE1u;
    for (uint32_t i = 0u; i < total; i++) {
        float speech = 0.0f;
        if (i >= n1 && i < n1 + n2) {
            double t = (double)i / 48000.0;
            speech = 0.1225f * (sinf((float)(2.0 * M_PI * 440.0 * t)) +
                                sinf((float)(2.0 * M_PI * 880.0 * t)) +
                                sinf((float)(2.0 * M_PI * 1320.0 * t)));
        }
        for (uint32_t c = 0u; c < 3u; c++) {
            in[(size_t)i * 3u + c] = speech + prng_rms(&rng, 0.05f);
        }
    }

    ntasi_mic_dsp_init(dsp, 48000u, 3u);
    struct ntasi_mic_dsp_config cfg;
    ntasi_mic_dsp_default_config(&cfg);
    cfg.mode = mode;
    cfg.agc_enabled = false;
    ntasi_mic_dsp_set_config(dsp, &cfg);

    for (uint32_t pos = 0u; pos < total; pos += 480u) {
        uint32_t n = (total - pos < 480u) ? (total - pos) : 480u;
        ntasi_mic_dsp_process(dsp, in + (size_t)pos * 3u, 3u,
                              out + (size_t)pos * 2u, 2u, n);
    }

    float in_noise = compute_rms(in, 3u, n1 + n2 + 12000u, 24000u);
    float out_noise = compute_rms(out, 2u, n1 + n2 + 12000u, 24000u);
    float in_speech = compute_rms(in, 3u, n1 + 4800u, 14400u);
    float out_speech = compute_rms(out, 2u, n1 + 4800u, 14400u);

    float noise_atten_db = 20.0f * log10f((in_noise + 1e-9f) / (out_noise + 1e-9f));
    float snr_in_db = 20.0f * log10f((in_speech + 1e-9f) / (in_noise + 1e-9f));
    float snr_out_db = 20.0f * log10f((out_speech + 1e-9f) / (out_noise + 1e-9f));
    float snr_gain_db = snr_out_db - snr_in_db;

    float peak = 0.0f;
    for (uint32_t i = 0u; i < total * 2u; i++) {
        assert(isfinite(out[i]));
        float a = fabsf(out[i]);
        if (a > peak) peak = a;
    }

    printf("%s: noise atten=%.2f dB, SNR gain=%.2f dB (%.1f->%.1f dB), peak=%.3f\n",
           label, noise_atten_db, snr_gain_db, snr_in_db, snr_out_db, peak);
    assert(noise_atten_db >= min_atten_db);
    assert(snr_gain_db >= 10.0f);
    assert(peak <= 0.99f);

    free(dsp);
    free(out);
    free(in);
}

static void test_rising_stationary_noise(const char *label, uint32_t mode, float min_atten_db)
{
    const uint32_t n_quiet = 24000u;  /* 0.5 s quiet ambient */
    const uint32_t n_loud = 144000u;  /* 3.0 s sudden coherent stationary noise */
    const uint32_t total = n_quiet + n_loud;
    float *in = (float *)calloc((size_t)total * 3u, sizeof(float));
    float *out = (float *)calloc((size_t)total * 2u, sizeof(float));
    struct ntasi_mic_dsp *dsp = (struct ntasi_mic_dsp *)calloc(1u, sizeof(*dsp));
    assert(in && out && dsp);

    uint32_t rng = 0x51A7BEEFu;
    for (uint32_t i = 0u; i < total; i++) {
        float s = prng_rms(&rng, (i < n_quiet) ? 0.002f : 0.06f);
        in[(size_t)i * 3u + 0u] = s;
        in[(size_t)i * 3u + 1u] = s;
        in[(size_t)i * 3u + 2u] = s;
    }

    ntasi_mic_dsp_init(dsp, 48000u, 3u);
    struct ntasi_mic_dsp_config cfg;
    ntasi_mic_dsp_default_config(&cfg);
    cfg.mode = mode;
    cfg.agc_enabled = true;
    ntasi_mic_dsp_set_config(dsp, &cfg);

    for (uint32_t pos = 0u; pos < total; pos += 480u) {
        uint32_t n = (total - pos < 480u) ? (total - pos) : 480u;
        ntasi_mic_dsp_process(dsp, in + (size_t)pos * 3u, 3u,
                              out + (size_t)pos * 2u, 2u, n);
    }

    float in_rms = compute_rms(in, 3u, total - 48000u, 48000u);
    float out_rms = compute_rms(out, 2u, total - 48000u, 48000u);
    float atten_db = 20.0f * log10f((in_rms + 1e-9f) / (out_rms + 1e-9f));
    struct ntasi_mic_dsp_telemetry tel;
    ntasi_mic_dsp_get_telemetry(dsp, &tel);

    printf("%s: atten=%.2f dB, vad=%u, agc=%.2f dB, gr=%.2f dB\n",
           label, atten_db, tel.voice_active, tel.agc_gain_db, tel.avg_gain_reduction_db);
    assert(atten_db >= min_atten_db);
    assert(tel.voice_active == 0u);
    assert(tel.agc_gain_db < 1.5f);

    free(dsp);
    free(out);
    free(in);
}

static void test_sustained_speech_no_ducking(const char *label, uint32_t mode)
{
    const uint32_t n_quiet = 24000u;   /* 0.5 s quiet */
    const uint32_t n_speech = 144000u; /* 3.0 s continuous modulated speech */
    const uint32_t total = n_quiet + n_speech;
    float *in = (float *)calloc((size_t)total * 3u, sizeof(float));
    float *out = (float *)calloc((size_t)total * 2u, sizeof(float));
    struct ntasi_mic_dsp *dsp = (struct ntasi_mic_dsp *)calloc(1u, sizeof(*dsp));
    assert(in && out && dsp);

    uint32_t rng = 0x13572468u;
    for (uint32_t i = 0u; i < total; i++) {
        float n = prng_rms(&rng, 0.002f);
        float s = 0.0f;
        if (i >= n_quiet) {
            float t = (float)(i - n_quiet) / 48000.0f;
            float env = 0.25f + 0.75f * fabsf(sinf(2.0f * 3.14159265f * 2.5f * t));
            s = env * (0.045f * sinf(2.0f * 3.14159265f * 220.0f * t) +
                       0.035f * sinf(2.0f * 3.14159265f * 660.0f * t) +
                       0.020f * sinf(2.0f * 3.14159265f * 1320.0f * t));
        }
        in[(size_t)i * 3u + 0u] = s + n;
        in[(size_t)i * 3u + 1u] = s + n;
        in[(size_t)i * 3u + 2u] = s + n;
    }

    ntasi_mic_dsp_init(dsp, 48000u, 3u);
    struct ntasi_mic_dsp_config cfg;
    ntasi_mic_dsp_default_config(&cfg);
    cfg.mode = mode;
    cfg.agc_enabled = false;
    ntasi_mic_dsp_set_config(dsp, &cfg);

    for (uint32_t pos = 0u; pos < total; pos += 480u) {
        uint32_t n = (total - pos < 480u) ? (total - pos) : 480u;
        ntasi_mic_dsp_process(dsp, in + (size_t)pos * 3u, 3u,
                              out + (size_t)pos * 2u, 2u, n);
    }

    float early_rms = compute_rms(out, 2u, n_quiet + 14400u, 33600u); /* 0.3..1.0 s */
    float late_rms  = compute_rms(out, 2u, n_quiet + 96000u, 48000u); /* 2.0..3.0 s */
    float drift_db  = 20.0f * log10f((late_rms + 1e-9f) / (early_rms + 1e-9f));
    printf("%s: early=%.4f late=%.4f drift=%.2f dB\n", label, early_rms, late_rms, drift_db);
    assert(drift_db >= -2.0f);

    free(dsp);
    free(out);
    free(in);
}

static void test_sudden_fan_no_agc_pump(void)
{
    const uint32_t n_quiet = 24000u; /* 0.5 s quiet */
    const uint32_t n_fan = 96000u;   /* 2.0 s sudden flat fan */
    const uint32_t total = n_quiet + n_fan;
    float *in = (float *)calloc((size_t)total * 3u, sizeof(float));
    float *out = (float *)calloc((size_t)total * 2u, sizeof(float));
    struct ntasi_mic_dsp *dsp = (struct ntasi_mic_dsp *)calloc(1u, sizeof(*dsp));
    assert(in && out && dsp);

    uint32_t rng = 0x2468ACE0u;
    for (uint32_t i = 0u; i < total; i++) {
        float s = prng_rms(&rng, (i < n_quiet) ? 0.002f : 0.025f);
        in[(size_t)i * 3u + 0u] = s;
        in[(size_t)i * 3u + 1u] = s;
        in[(size_t)i * 3u + 2u] = s;
    }

    ntasi_mic_dsp_init(dsp, 48000u, 3u);
    struct ntasi_mic_dsp_config cfg;
    ntasi_mic_dsp_default_config(&cfg);
    cfg.mode = NTASI_MIC_DSP_MODE_BALANCED;
    cfg.agc_enabled = true;
    ntasi_mic_dsp_set_config(dsp, &cfg);

    float max_agc_db = -100.0f;
    for (uint32_t pos = 0u; pos < total; pos += 480u) {
        uint32_t n = (total - pos < 480u) ? (total - pos) : 480u;
        ntasi_mic_dsp_process(dsp, in + (size_t)pos * 3u, 3u,
                              out + (size_t)pos * 2u, 2u, n);
        struct ntasi_mic_dsp_telemetry tel;
        ntasi_mic_dsp_get_telemetry(dsp, &tel);
        if (tel.agc_gain_db > max_agc_db) {
            max_agc_db = tel.agc_gain_db;
        }
    }
    struct ntasi_mic_dsp_telemetry tel_end;
    ntasi_mic_dsp_get_telemetry(dsp, &tel_end);
    printf("fan-agc-pump(balanced): max_agc=%.2f dB end_agc=%.2f dB vad=%u\n",
           max_agc_db, tel_end.agc_gain_db, tel_end.voice_active);
    assert(max_agc_db < 3.0f);
    assert(tel_end.agc_gain_db < 0.8f);
    assert(tel_end.voice_active == 0u);

    free(dsp);
    free(out);
    free(in);
}

static void test_impulsive_click_resilience(void)
{
    const uint32_t total = 96000u; /* 2.0 s */
    float *in = (float *)calloc((size_t)total * 3u, sizeof(float));
    float *out = (float *)calloc((size_t)total * 2u, sizeof(float));
    struct ntasi_mic_dsp *dsp = (struct ntasi_mic_dsp *)calloc(1u, sizeof(*dsp));
    assert(in && out && dsp);

    uint32_t rng = 0xDEADBEEFu;
    for (uint32_t i = 0u; i < total; i++) {
        float s = prng_rms(&rng, 0.002f);
        if (i >= 48000u && i < 84000u) {
            float t = (float)(i - 48000u) / 48000.0f;
            float env = 0.25f + 0.75f * fabsf(sinf(2.0f * 3.14159265f * 3.0f * t));
            s += env * 0.06f * sinf(2.0f * 3.14159265f * 440.0f * t);
        }
        in[(size_t)i * 3u + 0u] = s;
        in[(size_t)i * 3u + 1u] = s;
        in[(size_t)i * 3u + 2u] = s;
    }
    const uint32_t click_pos[4] = { 12000u, 24000u, 36000u, 44000u };
    for (uint32_t c = 0u; c < 4u; c++) {
        for (uint32_t j = 0u; j < 200u; j++) {
            float burst = 0.9f * expf(-(float)j / 40.0f);
            uint32_t idx = click_pos[c] + j;
            in[(size_t)idx * 3u + 0u] += burst;
            in[(size_t)idx * 3u + 1u] += burst;
            in[(size_t)idx * 3u + 2u] += burst;
        }
    }

    ntasi_mic_dsp_init(dsp, 48000u, 3u);
    struct ntasi_mic_dsp_config cfg;
    ntasi_mic_dsp_default_config(&cfg);
    cfg.mode = NTASI_MIC_DSP_MODE_BALANCED;
    cfg.agc_enabled = false;
    ntasi_mic_dsp_set_config(dsp, &cfg);

    for (uint32_t pos = 0u; pos < total; pos += 480u) {
        uint32_t n = (total - pos < 480u) ? (total - pos) : 480u;
        ntasi_mic_dsp_process(dsp, in + (size_t)pos * 3u, 3u,
                              out + (size_t)pos * 2u, 2u, n);
    }

    float peak = 0.0f;
    for (uint32_t i = 0u; i < total * 2u; i++) {
        assert(isfinite(out[i]));
        float a = fabsf(out[i]);
        if (a > peak) peak = a;
    }
    float in_speech = compute_rms(in, 3u, 52000u, 24000u);
    float out_speech = compute_rms(out, 2u, 52000u, 24000u);
    float delta_db = 20.0f * log10f((out_speech + 1e-9f) / (in_speech + 1e-9f));
    printf("impulsive-clicks: peak=%.3f post-click-speech-delta=%.2f dB\n", peak, delta_db);
    assert(peak < 0.985f);
    assert(delta_db >= -2.5f);

    free(dsp);
    free(out);
    free(in);
}

static void test_channels_nan_and_speed(void)
{
    struct ntasi_mic_dsp *dsp = (struct ntasi_mic_dsp *)calloc(1u, sizeof(*dsp));
    assert(dsp);

    const uint32_t in_chs[]  = { 3u, 3u, 3u, 2u, 2u, 1u };
    const uint32_t out_chs[] = { 2u, 1u, 3u, 2u, 1u, 1u };
    float in[512u * 3u];
    float out[512u * 3u];

    for (size_t k = 0u; k < 6u; k++) {
        uint32_t ic = in_chs[k], oc = out_chs[k];
        ntasi_mic_dsp_init(dsp, 48000u, ic);
        for (uint32_t i = 0u; i < 512u * ic; i++) {
            in[i] = 0.1f * sinf((float)i * 0.05f);
        }
        /* Inject NaN / Inf / subnormal */
        in[0] = NAN;
        in[1] = INFINITY;
        in[2] = -INFINITY;
        ntasi_mic_dsp_process(dsp, in, ic, out, oc, 0u);
        ntasi_mic_dsp_process(dsp, in, ic, out, oc, 512u);
        for (uint32_t i = 0u; i < 512u * oc; i++) {
            assert(isfinite(out[i]));
        }
    }

    /* Speed check: 1 s (48,000 frames) of 3-mic MVDR + NS */
    const uint32_t total = 48000u;
    float *big_in = (float *)calloc((size_t)total * 3u, sizeof(float));
    float *big_out = (float *)calloc((size_t)total * 2u, sizeof(float));
    assert(big_in && big_out);
    uint32_t rng = 0xCAFEBABEu;
    for (uint32_t i = 0u; i < total * 3u; i++) {
        big_in[i] = prng_rms(&rng, 0.05f);
    }
    ntasi_mic_dsp_init(dsp, 48000u, 3u);
    clock_t t0 = clock();
    for (uint32_t pos = 0u; pos < total; pos += 480u) {
        ntasi_mic_dsp_process(dsp, big_in + (size_t)pos * 3u, 3u,
                              big_out + (size_t)pos * 2u, 2u, 480u);
    }
    clock_t t1 = clock();
    double ms = 1000.0 * (double)(t1 - t0) / (double)CLOCKS_PER_SEC;
    printf("speed(1s 3ch->2ch MVDR+NS): %.2f ms\n", ms);
    struct ntasi_mic_dsp_telemetry tel;
    ntasi_mic_dsp_get_telemetry(dsp, &tel);
    assert(tel.frames_processed == total);

    free(big_out);
    free(big_in);
    free(dsp);
}

int main(void)
{
    test_unity_gain_and_chunking();
    test_hpf_80hz();
    {
        const float g1[3] = { 1.0f, 1.0f, 1.0f };
        const int p1[3] = { 0, 1, 2 };
        run_mvdr_case("mvdr(nominal)", g1, p1, 12.0f, 2.0f);
    }
    {
        const float g2[3] = { 1.0f, 0.65f, 1.45f };
        const int p2[3] = { 2, 0, 1 };
        run_mvdr_case("mvdr(perm+gain)", g2, p2, 10.0f, 3.0f);
    }
    test_ns_mode("ns(balanced)", NTASI_MIC_DSP_MODE_BALANCED, 14.0f);
    test_ns_mode("ns(strong)", NTASI_MIC_DSP_MODE_STRONG, 20.0f);
    test_rising_stationary_noise("rising-noise(balanced)", NTASI_MIC_DSP_MODE_BALANCED, 12.0f);
    test_rising_stationary_noise("rising-noise(strong)", NTASI_MIC_DSP_MODE_STRONG, 17.0f);
    test_sustained_speech_no_ducking("sustained-speech(balanced)", NTASI_MIC_DSP_MODE_BALANCED);
    test_sustained_speech_no_ducking("sustained-speech(strong)", NTASI_MIC_DSP_MODE_STRONG);
    test_sudden_fan_no_agc_pump();
    test_impulsive_click_resilience();
    test_channels_nan_and_speed();
    puts("apple-mic-dsp-core: ok");
    return 0;
}
