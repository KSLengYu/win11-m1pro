/* SPDX-License-Identifier: MIT */
#include "AppleMicDspCore.h"

#include <math.h>
#include <string.h>

#ifndef NTASI_PI_F
#define NTASI_PI_F 3.14159265358979323846f
#endif

static float clampf(float x, float lo, float hi)
{
    if (!isfinite(x)) {
        return lo;
    }
    if (x < lo) {
        return lo;
    }
    if (x > hi) {
        return hi;
    }
    return x;
}

static float sanitize_f(float x)
{
    if (!isfinite(x)) {
        return 0.0f;
    }
    return clampf(x, -4.0f, 4.0f);
}

static float pwr_to_db(float pwr)
{
    if (!(pwr > 1e-12f)) {
        return -120.0f;
    }
    return 10.0f * log10f(pwr);
}

static float lin_to_db(float lin)
{
    if (!(lin > 1e-6f)) {
        return -120.0f;
    }
    return 20.0f * log10f(lin);
}

static float db_to_lin(float db)
{
    return powf(10.0f, db / 20.0f);
}

static float biquad_step(struct ntasi_mic_dsp_biquad *bq, float x)
{
    float y = bq->b0 * x + bq->z1;
    bq->z1 = bq->b1 * x - bq->a1 * y + bq->z2;
    bq->z2 = bq->b2 * x - bq->a2 * y;
    return y;
}

static void init_hpf_biquad(struct ntasi_mic_dsp_biquad *bq, float fs, float fc)
{
    float omega = 2.0f * NTASI_PI_F * fc / fs;
    float cs = cosf(omega);
    float sn = sinf(omega);
    float q = 0.70710678f;
    float alpha = sn / (2.0f * q);
    float a0 = 1.0f + alpha;

    bq->b0 = ((1.0f + cs) * 0.5f) / a0;
    bq->b1 = (-(1.0f + cs)) / a0;
    bq->b2 = ((1.0f + cs) * 0.5f) / a0;
    bq->a1 = (-2.0f * cs) / a0;
    bq->a2 = (1.0f - alpha) / a0;
    bq->z1 = 0.0f;
    bq->z2 = 0.0f;
}

static void init_fft_tables(struct ntasi_mic_dsp *dsp)
{
    const uint32_t n = NTASI_MIC_DSP_FFT_SIZE;
    for (uint32_t i = 0u; i < n; i++) {
        /* sqrt(periodic Hann): analysis * synthesis = Hann, exact 50% COLA unity sum. */
        float h = 0.5f * (1.0f - cosf((2.0f * NTASI_PI_F * (float)i) / (float)n));
        dsp->window[i] = sqrtf(h > 0.0f ? h : 0.0f);

        uint32_t x = i;
        uint32_t r = 0u;
        for (uint32_t b = 0u; b < 9u; b++) {
            r = (r << 1u) | (x & 1u);
            x >>= 1u;
        }
        dsp->bitrev[i] = (uint16_t)r;
    }
    for (uint32_t k = 0u; k < n / 2u; k++) {
        float ang = -2.0f * NTASI_PI_F * (float)k / (float)n;
        dsp->twiddle_re[k] = cosf(ang);
        dsp->twiddle_im[k] = sinf(ang);
    }
}

static void fft_radix2(const struct ntasi_mic_dsp *dsp, float *re, float *im, bool inverse)
{
    const uint32_t n = NTASI_MIC_DSP_FFT_SIZE;
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t j = dsp->bitrev[i];
        if (j > i) {
            float tr = re[i]; re[i] = re[j]; re[j] = tr;
            float ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }

    for (uint32_t len = 2u; len <= n; len <<= 1u) {
        uint32_t half = len >> 1u;
        uint32_t step = n / len;
        for (uint32_t i = 0u; i < n; i += len) {
            uint32_t tw = 0u;
            for (uint32_t j = 0u; j < half; j++) {
                float wr = dsp->twiddle_re[tw];
                float wi = inverse ? -dsp->twiddle_im[tw] : dsp->twiddle_im[tw];
                tw += step;

                uint32_t u = i + j;
                uint32_t v = u + half;
                float vr = re[v] * wr - im[v] * wi;
                float vi = re[v] * wi + im[v] * wr;
                re[v] = re[u] - vr;
                im[v] = im[u] - vi;
                re[u] += vr;
                im[u] += vi;
            }
        }
    }

    if (inverse) {
        float inv_n = 1.0f / (float)n;
        for (uint32_t i = 0u; i < n; i++) {
            re[i] *= inv_n;
            im[i] *= inv_n;
        }
    }
}

/* Exponential integral E1(x) for x > 0 (Abramowitz & Stegun 5.1.53 / 5.1.56). */
static float exp_half_e1(float v)
{
    if (!(v > 1e-6f)) {
        v = 1e-6f;
    }
    if (v > 20.0f) {
        return 1.0f;
    }
    float e1;
    if (v <= 1.0f) {
        e1 = -logf(v) - 0.57721566f +
             v * (0.99999193f +
             v * (-0.24991055f +
             v * (0.05519968f +
             v * (-0.00976004f +
             v * 0.00107857f))));
    } else {
        float num = v * (v * (v * (v + 8.5733287401f) + 18.0590169730f) + 8.6347608925f) + 0.2677737343f;
        float den = v * (v * (v * (v + 9.5733223454f) + 25.6329561486f) + 21.0996530827f) + 3.9584969228f;
        e1 = (num / (den * v)) * expf(-v);
    }
    if (!(e1 >= 0.0f)) {
        e1 = 0.0f;
    }
    if (e1 > 16.0f) {
        e1 = 16.0f;
    }
    return expf(0.5f * e1);
}

/* Complex helper: out = a * conj(b) */
static void c_mul_conj(float ar, float ai, float br, float bi, float *orr, float *oi)
{
    *orr = ar * br + ai * bi;
    *oi  = ai * br - ar * bi;
}

/* Exact 3x3 Hermitian Cholesky solve: (M + load*I) * u = d. */
static bool solve_herm3(const struct ntasi_mic_dsp_herm3 *m, float load,
                        const float d_re[3], const float d_im[3],
                        float u_re[3], float u_im[3])
{
    float a00 = m->d0 + load;
    float a11 = m->d1 + load;
    float a22 = m->d2 + load;
    if (!(a00 > 1e-12f)) {
        return false;
    }

    float l00 = sqrtf(a00);
    float inv_l00 = 1.0f / l00;

    /* l10 = conj(r01) / l00, l20 = conj(r02) / l00 */
    float l10_re =  m->r01_re * inv_l00;
    float l10_im = -m->r01_im * inv_l00;
    float l20_re =  m->r02_re * inv_l00;
    float l20_im = -m->r02_im * inv_l00;

    float d11 = a11 - (l10_re * l10_re + l10_im * l10_im);
    if (!(d11 > 1e-12f)) {
        return false;
    }
    float l11 = sqrtf(d11);
    float inv_l11 = 1.0f / l11;

    /* l21 = (conj(r12) - l20 * conj(l10)) / l11 */
    float prod_re, prod_im;
    c_mul_conj(l20_re, l20_im, l10_re, l10_im, &prod_re, &prod_im);
    float l21_re = ( m->r12_re - prod_re) * inv_l11;
    float l21_im = (-m->r12_im - prod_im) * inv_l11;

    float d22 = a22 - (l20_re * l20_re + l20_im * l20_im) - (l21_re * l21_re + l21_im * l21_im);
    if (!(d22 > 1e-12f)) {
        return false;
    }
    float l22 = sqrtf(d22);
    float inv_l22 = 1.0f / l22;

    /* Forward substitution: L * y = d */
    float y0_re = d_re[0] * inv_l00;
    float y0_im = d_im[0] * inv_l00;

    float y1_re = (d_re[1] - (l10_re * y0_re - l10_im * y0_im)) * inv_l11;
    float y1_im = (d_im[1] - (l10_re * y0_im + l10_im * y0_re)) * inv_l11;

    float t2_re = (l20_re * y0_re - l20_im * y0_im) + (l21_re * y1_re - l21_im * y1_im);
    float t2_im = (l20_re * y0_im + l20_im * y0_re) + (l21_re * y1_im + l21_im * y1_re);
    float y2_re = (d_re[2] - t2_re) * inv_l22;
    float y2_im = (d_im[2] - t2_im) * inv_l22;

    /* Back substitution: L^H * u = y */
    u_re[2] = y2_re * inv_l22;
    u_im[2] = y2_im * inv_l22;

    float c21_re, c21_im;
    c_mul_conj(u_re[2], u_im[2], l21_re, l21_im, &c21_re, &c21_im);
    /* conj(l21) * u2 = conj(l21_re + j l21_im) * (u2_re + j u2_im) = (l21_re*u2_re + l21_im*u2_im) + j(l21_re*u2_im - l21_im*u2_re) */
    u_re[1] = (y1_re - c21_re) * inv_l11;
    u_im[1] = (y1_im - c21_im) * inv_l11;

    float c10_re, c10_im, c20_re, c20_im;
    c_mul_conj(u_re[1], u_im[1], l10_re, l10_im, &c10_re, &c10_im);
    c_mul_conj(u_re[2], u_im[2], l20_re, l20_im, &c20_re, &c20_im);
    u_re[0] = (y0_re - c10_re - c20_re) * inv_l00;
    u_im[0] = (y0_im - c10_im - c20_im) * inv_l00;

    return isfinite(u_re[0]) && isfinite(u_im[0]) &&
           isfinite(u_re[1]) && isfinite(u_im[1]) &&
           isfinite(u_re[2]) && isfinite(u_im[2]);
}

static void herm3_update(struct ntasi_mic_dsp_herm3 *m, float alpha,
                         const float xr[3], const float xi[3])
{
    float keep = 1.0f - alpha;
    float p01r, p01i, p02r, p02i, p12r, p12i;
    c_mul_conj(xr[0], xi[0], xr[1], xi[1], &p01r, &p01i);
    c_mul_conj(xr[0], xi[0], xr[2], xi[2], &p02r, &p02i);
    c_mul_conj(xr[1], xi[1], xr[2], xi[2], &p12r, &p12i);

    m->d0 = keep * m->d0 + alpha * (xr[0] * xr[0] + xi[0] * xi[0]);
    m->d1 = keep * m->d1 + alpha * (xr[1] * xr[1] + xi[1] * xi[1]);
    m->d2 = keep * m->d2 + alpha * (xr[2] * xr[2] + xi[2] * xi[2]);
    m->r01_re = keep * m->r01_re + alpha * p01r;
    m->r01_im = keep * m->r01_im + alpha * p01i;
    m->r02_re = keep * m->r02_re + alpha * p02r;
    m->r02_im = keep * m->r02_im + alpha * p02i;
    m->r12_re = keep * m->r12_re + alpha * p12r;
    m->r12_im = keep * m->r12_im + alpha * p12i;
}

static void adapt_steering_vector(const struct ntasi_mic_dsp_herm3 *rxx,
                                  const struct ntasi_mic_dsp_herm3 *rnn,
                                  float d_re[3], float d_im[3])
{
    /* Compute one power-iteration step on Rss = Rxx - Rnn (diagonals floored >= 0). */
    float s00 = rxx->d0 - rnn->d0;
    float s11 = rxx->d1 - rnn->d1;
    float s22 = rxx->d2 - rnn->d2;
    if (s00 < 0.0f) s00 = 0.0f;
    if (s11 < 0.0f) s11 = 0.0f;
    if (s22 < 0.0f) s22 = 0.0f;

    float s01r = rxx->r01_re - rnn->r01_re, s01i = rxx->r01_im - rnn->r01_im;
    float s02r = rxx->r02_re - rnn->r02_re, s02i = rxx->r02_im - rnn->r02_im;
    float s12r = rxx->r12_re - rnn->r12_re, s12i = rxx->r12_im - rnn->r12_im;

    float vr[3], vi[3];
    vr[0] = s00 * d_re[0] + (s01r * d_re[1] - s01i * d_im[1]) + (s02r * d_re[2] - s02i * d_im[2]);
    vi[0] = s00 * d_im[0] + (s01r * d_im[1] + s01i * d_re[1]) + (s02r * d_im[2] + s02i * d_re[2]);

    vr[1] = (s01r * d_re[0] + s01i * d_im[0]) + s11 * d_re[1] + (s12r * d_re[2] - s12i * d_im[2]);
    vi[1] = (s01r * d_im[0] - s01i * d_re[0]) + s11 * d_im[1] + (s12r * d_im[2] + s12i * d_re[2]);

    vr[2] = (s02r * d_re[0] + s02i * d_im[0]) + (s12r * d_re[1] + s12i * d_im[1]) + s22 * d_re[2];
    vi[2] = (s02r * d_im[0] - s02i * d_re[0]) + (s12r * d_im[1] - s12i * d_re[1]) + s22 * d_im[2];

    float norm2 = (vr[0] * vr[0] + vi[0] * vi[0]) +
                  (vr[1] * vr[1] + vi[1] * vi[1]) +
                  (vr[2] * vr[2] + vi[2] * vi[2]);
    if (!(norm2 > 1e-12f)) {
        return;
    }

    /* Phase-reference to channel 0 so d[0] is real >= 0. */
    float p0 = sqrtf(vr[0] * vr[0] + vi[0] * vi[0]);
    if (p0 > 1e-6f) {
        float pr = vr[0] / p0;
        float pi = vi[0] / p0;
        for (uint32_t c = 0u; c < 3u; c++) {
            float rr, ii;
            c_mul_conj(vr[c], vi[c], pr, pi, &rr, &ii);
            vr[c] = rr;
            vi[c] = ii;
        }
    }

    /* Scale so ||v||^2 = 3.0f (unity target gain convention). */
    float sc = sqrtf(3.0f / norm2);
    for (uint32_t c = 0u; c < 3u; c++) {
        d_re[c] = 0.88f * d_re[c] + 0.12f * (vr[c] * sc);
        d_im[c] = 0.88f * d_im[c] + 0.12f * (vi[c] * sc);
    }

    /* Mildly anchor toward broadside [1,1,1] to avoid silent drift. */
    for (uint32_t c = 0u; c < 3u; c++) {
        d_re[c] = 0.96f * d_re[c] + 0.04f;
        d_im[c] = 0.96f * d_im[c];
    }

    float n2 = 0.0f;
    for (uint32_t c = 0u; c < 3u; c++) {
        n2 += d_re[c] * d_re[c] + d_im[c] * d_im[c];
    }
    if (n2 > 1e-8f) {
        float ns = sqrtf(3.0f / n2);
        for (uint32_t c = 0u; c < 3u; c++) {
            d_re[c] *= ns;
            d_im[c] *= ns;
        }
    }
}

void ntasi_mic_dsp_default_config(struct ntasi_mic_dsp_config *cfg)
{
    if (cfg == NULL) {
        return;
    }
    cfg->mode = NTASI_MIC_DSP_MODE_BALANCED;
    cfg->beamforming_enabled = true;
    cfg->noise_suppression_enabled = true;
    cfg->agc_enabled = true;
    cfg->hpf_enabled = true;
    cfg->ns_floor_db = 0.0f;
}

void ntasi_mic_dsp_reset(struct ntasi_mic_dsp *dsp)
{
    if (dsp == NULL) {
        return;
    }
    uint32_t fs = dsp->sample_rate ? dsp->sample_rate : NTASI_MIC_DSP_SAMPLE_RATE;
    dsp->hop_count = 0u;
    dsp->in_pos = 0u;
    dsp->out_read_pos = 0u;
    dsp->out_avail = 0u;

    for (uint32_t c = 0u; c < NTASI_MIC_DSP_MAX_CHANNELS; c++) {
        init_hpf_biquad(&dsp->hpf[c], (float)fs, 80.0f);
        dsp->ch_pwr_ema[c] = 1e-4f;
        dsp->ch_bal_gain[c] = 1.0f;
    }

    memset(dsp->in_buf, 0, sizeof(dsp->in_buf));
    memset(dsp->ola_tail, 0, sizeof(dsp->ola_tail));
    memset(dsp->out_queue, 0, sizeof(dsp->out_queue));
    memset(dsp->rnn, 0, sizeof(dsp->rnn));
    memset(dsp->rxx, 0, sizeof(dsp->rxx));

    for (uint32_t k = 0u; k < NTASI_MIC_DSP_BINS; k++) {
        dsp->rnn[k].d0 = 1e-6f;
        dsp->rnn[k].d1 = 1e-6f;
        dsp->rnn[k].d2 = 1e-6f;
        for (uint32_t c = 0u; c < NTASI_MIC_DSP_MAX_CHANNELS; c++) {
            dsp->steer_re[k][c] = 1.0f;
            dsp->steer_im[k][c] = 0.0f;
        }
        dsp->p_smooth[k] = 0.0f;
        dsp->noise_psd[k] = 1e-4f;
        dsp->minstat_cur[k] = 1e6f;
        for (uint32_t w = 0u; w < NTASI_MIC_DSP_MINSTAT_WINS; w++) {
            dsp->minstat_hist[w][k] = 1e6f;
        }
        dsp->prev_gain[k] = 1.0f;
        dsp->prev_gamma[k] = 1.0f;
        dsp->gain_buf[k] = 1.0f;
    }
    dsp->minstat_win_idx = 0u;
    dsp->minstat_hop_idx = 0u;
    dsp->agc_gain = 1.0f;
    dsp->vad_onset_hops = 0u;
    dsp->sig_fast_pwr = 0.0f;
    memset(dsp->env_hist_db, 0, sizeof(dsp->env_hist_db));
    dsp->env_hist_pos = 0u;
    dsp->env_hist_count = 0u;
    dsp->steady_hops = 0u;

    memset(&dsp->telemetry, 0, sizeof(dsp->telemetry));
    for (uint32_t c = 0u; c < NTASI_MIC_DSP_MAX_CHANNELS; c++) {
        dsp->telemetry.input_rms_db[c] = -120.0f;
    }
    dsp->telemetry.output_rms_db = -120.0f;
    dsp->telemetry.noise_floor_db = -120.0f;
}

void ntasi_mic_dsp_init(struct ntasi_mic_dsp *dsp, uint32_t sample_rate,
                        uint32_t in_channels)
{
    if (dsp == NULL) {
        return;
    }
    memset(dsp, 0, sizeof(*dsp));
    dsp->sample_rate = (sample_rate >= 8000u && sample_rate <= 192000u)
                           ? sample_rate
                           : NTASI_MIC_DSP_SAMPLE_RATE;
    if (in_channels < 1u) {
        in_channels = 1u;
    } else if (in_channels > NTASI_MIC_DSP_MAX_CHANNELS) {
        in_channels = NTASI_MIC_DSP_MAX_CHANNELS;
    }
    dsp->in_channels = in_channels;
    ntasi_mic_dsp_default_config(&dsp->cfg);
    init_fft_tables(dsp);
    ntasi_mic_dsp_reset(dsp);
}

void ntasi_mic_dsp_set_config(struct ntasi_mic_dsp *dsp,
                              const struct ntasi_mic_dsp_config *cfg)
{
    if (dsp == NULL || cfg == NULL) {
        return;
    }
    dsp->cfg = *cfg;
    if (dsp->cfg.mode > NTASI_MIC_DSP_MODE_BEAMFORM_ONLY) {
        dsp->cfg.mode = NTASI_MIC_DSP_MODE_BALANCED;
    }
}

void ntasi_mic_dsp_get_telemetry(const struct ntasi_mic_dsp *dsp,
                                 struct ntasi_mic_dsp_telemetry *out)
{
    if (dsp == NULL || out == NULL) {
        return;
    }
    *out = dsp->telemetry;
}

uint32_t ntasi_mic_dsp_latency_frames(void)
{
    return NTASI_MIC_DSP_HOP_SIZE;
}

static void process_hop(struct ntasi_mic_dsp *dsp)
{
    const uint32_t n = NTASI_MIC_DSP_FFT_SIZE;
    const uint32_t hop = NTASI_MIC_DSP_HOP_SIZE;
    const uint32_t bins = NTASI_MIC_DSP_BINS;
    const uint32_t ch = dsp->in_channels;
    const uint32_t mode = dsp->cfg.mode;
    const bool use_bf = (ch == 3u) && (mode != NTASI_MIC_DSP_MODE_OFF) &&
                        dsp->cfg.beamforming_enabled;
    const bool use_ns = (mode == NTASI_MIC_DSP_MODE_BALANCED ||
                         mode == NTASI_MIC_DSP_MODE_STRONG) &&
                        dsp->cfg.noise_suppression_enabled;

    float floor_db = -18.0f;
    if (dsp->cfg.ns_floor_db < -1.0f) {
        floor_db = clampf(dsp->cfg.ns_floor_db, -40.0f, -3.0f);
    } else if (mode == NTASI_MIC_DSP_MODE_STRONG) {
        floor_db = -26.0f;
    }
    float g_min = db_to_lin(floor_db);

    /* Per-channel hop RMS for balancing, modulation tracking & telemetry */
    float hop_pwr[NTASI_MIC_DSP_MAX_CHANNELS] = { 0.0f, 0.0f, 0.0f };
    float mean_hop_pwr = 0.0f;
    for (uint32_t c = 0u; c < ch; c++) {
        float acc = 0.0f;
        for (uint32_t i = hop; i < n; i++) {
            float s = dsp->in_buf[c][i];
            acc += s * s;
        }
        hop_pwr[c] = acc / (float)hop;
        mean_hop_pwr += hop_pwr[c];
        dsp->telemetry.input_rms_db[c] = pwr_to_db(hop_pwr[c]);
    }
    mean_hop_pwr /= (float)ch;

    /* Track 25 ms input envelope & rolling ~0.34 s modulation std (dB). */
    dsp->sig_fast_pwr = (dsp->hop_count == 0u)
                            ? mean_hop_pwr
                            : (0.80f * dsp->sig_fast_pwr + 0.20f * mean_hop_pwr);
    float fast_db = pwr_to_db(dsp->sig_fast_pwr);
    if ((dsp->hop_count & 1u) == 0u) {
        dsp->env_hist_db[dsp->env_hist_pos] = fast_db;
        dsp->env_hist_pos = (dsp->env_hist_pos + 1u) % NTASI_MIC_DSP_ENV_HIST_LEN;
        if (dsp->env_hist_count < NTASI_MIC_DSP_ENV_HIST_LEN) {
            dsp->env_hist_count++;
        }
    }
    float env_std_db = 0.0f;
    if (dsp->env_hist_count >= 16u) {
        float mean = 0.0f;
        for (uint32_t i = 0u; i < dsp->env_hist_count; i++) {
            mean += dsp->env_hist_db[i];
        }
        mean /= (float)dsp->env_hist_count;
        float var = 0.0f;
        for (uint32_t i = 0u; i < dsp->env_hist_count; i++) {
            float d = dsp->env_hist_db[i] - mean;
            var += d * d;
        }
        env_std_db = sqrtf(var / (float)dsp->env_hist_count);
    }
    bool env_ready = (dsp->env_hist_count >= NTASI_MIC_DSP_ENV_HIST_LEN);
    bool is_modulated = (!env_ready) ? true : (env_std_db >= 1.35f);
    if (env_ready && env_std_db < 1.05f && fast_db > -65.0f) {
        if (dsp->steady_hops < 200u) {
            dsp->steady_hops++;
        }
    } else {
        dsp->steady_hops = 0u;
    }
    if (ch == 3u && mode != NTASI_MIC_DSP_MODE_OFF) {
        float mean_p = (hop_pwr[0] + hop_pwr[1] + hop_pwr[2]) / 3.0f;
        if (mean_p > 1e-6f) {
            for (uint32_t c = 0u; c < 3u; c++) {
                dsp->ch_pwr_ema[c] = 0.992f * dsp->ch_pwr_ema[c] + 0.008f * hop_pwr[c];
            }
            float ema_avg = (dsp->ch_pwr_ema[0] + dsp->ch_pwr_ema[1] + dsp->ch_pwr_ema[2]) / 3.0f;
            float rms_avg = sqrtf(ema_avg);
            if (rms_avg > 1e-4f) {
                for (uint32_t c = 0u; c < 3u; c++) {
                    float target = rms_avg / (sqrtf(dsp->ch_pwr_ema[c]) + 1e-6f);
                    dsp->ch_bal_gain[c] = clampf(target, 0.5f, 2.0f);
                }
            }
        }
    } else {
        for (uint32_t c = 0u; c < 3u; c++) {
            dsp->ch_bal_gain[c] = 1.0f;
        }
    }

    /* Window & forward FFT per channel */
    for (uint32_t c = 0u; c < ch; c++) {
        float bal = (mode == NTASI_MIC_DSP_MODE_OFF) ? 1.0f : dsp->ch_bal_gain[c];
        for (uint32_t i = 0u; i < n; i++) {
            dsp->fft_re[c][i] = dsp->in_buf[c][i] * bal * dsp->window[i];
            dsp->fft_im[c][i] = 0.0f;
        }
        fft_radix2(dsp, dsp->fft_re[c], dsp->fft_im[c], false);
    }

    /* Minimum-statistics window rotation */
    uint32_t completed_wins = dsp->hop_count / NTASI_MIC_DSP_MINSTAT_HOPS;
    if (completed_wins > NTASI_MIC_DSP_MINSTAT_WINS) {
        completed_wins = NTASI_MIC_DSP_MINSTAT_WINS;
    }
    bool rotate_minstat = false;
    dsp->minstat_hop_idx++;
    if (dsp->minstat_hop_idx >= NTASI_MIC_DSP_MINSTAT_HOPS) {
        dsp->minstat_hop_idx = 0u;
        rotate_minstat = true;
    }

    float sum_coh = 0.0f;
    float sum_gr_db = 0.0f;
    float sum_noise = 0.0f;
    float sum_sig_pwr = 0.0f;
    uint32_t speech_bins = 0u;
    const float inv_ch = 1.0f / (float)ch;
    const float fs_bin = (float)dsp->sample_rate / (float)n;
    const bool init_fast = (dsp->hop_count < 24u);

    for (uint32_t k = 0u; k < bins; k++) {
        float xr[3] = { 0.0f, 0.0f, 0.0f };
        float xi[3] = { 0.0f, 0.0f, 0.0f };
        float sum_r = 0.0f, sum_i = 0.0f, avg_ch_pow = 0.0f;

        for (uint32_t c = 0u; c < ch; c++) {
            xr[c] = dsp->fft_re[c][k];
            xi[c] = dsp->fft_im[c][k];
            sum_r += xr[c];
            sum_i += xi[c];
            avg_ch_pow += xr[c] * xr[c] + xi[c] * xi[c];
        }
        avg_ch_pow *= inv_ch;
        float y0_r = sum_r * inv_ch;
        float y0_i = sum_i * inv_ch;
        float y0_pow = y0_r * y0_r + y0_i * y0_i;
        float coh = clampf(y0_pow / (avg_ch_pow + 1e-12f), 0.0f, 1.5f);

        float yr = y0_r;
        float yi = y0_i;

        /* Pre-beamformer SPP estimate for covariance gating */
        float n_psd = dsp->noise_psd[k];
        float raw_gamma = y0_pow / (n_psd + 1e-12f);
        float snr_prob = clampf((raw_gamma - 1.5f) / 4.5f, 0.0f, 1.0f);
        float coh_prob = (ch == 3u) ? clampf((coh - 0.35f) / 0.50f, 0.0f, 1.0f) : 1.0f;
        float spp_in = snr_prob * coh_prob;

        if (use_bf && k > 0u && k < bins - 1u) {
            /* Update noise covariance when speech probability is low or during init. */
            float alpha_n = init_fast ? 0.14f : ((1.0f - spp_in) * 0.06f);
            if (init_fast || spp_in < 0.55f) {
                herm3_update(&dsp->rnn[k], alpha_n, xr, xi);
            }

            /* Gently adapt steering vector on high-SNR coherent speech bins. */
            if (!init_fast && spp_in > 0.78f && raw_gamma > 4.0f) {
                herm3_update(&dsp->rxx[k], 0.03f, xr, xi);
                adapt_steering_vector(&dsp->rxx[k], &dsp->rnn[k],
                                      dsp->steer_re[k], dsp->steer_im[k]);
            }

            /* Diagonal loading for stability & white-noise gain control. */
            const struct ntasi_mic_dsp_herm3 *rnn = &dsp->rnn[k];
            float tr = (rnn->d0 + rnn->d1 + rnn->d2) / 3.0f;
            float load = (0.04f * tr > 1e-8f) ? (0.04f * tr) : 1e-8f;
            float u_re[3], u_im[3];
            bool ok = solve_herm3(rnn, load, dsp->steer_re[k], dsp->steer_im[k], u_re, u_im);
            if (!ok) {
                load = (0.20f * tr > 1e-7f) ? (0.20f * tr) : 1e-7f;
                ok = solve_herm3(rnn, load, dsp->steer_re[k], dsp->steer_im[k], u_re, u_im);
            }

            if (ok) {
                float denom = 0.0f;
                for (uint32_t c = 0u; c < 3u; c++) {
                    denom += dsp->steer_re[k][c] * u_re[c] + dsp->steer_im[k][c] * u_im[c];
                }
                if (denom > 1e-12f && isfinite(denom)) {
                    float inv_d = 1.0f / denom;
                    float wr[3], wi[3], wng = 0.0f;
                    for (uint32_t c = 0u; c < 3u; c++) {
                        wr[c] = u_re[c] * inv_d;
                        wi[c] = u_im[c] * inv_d;
                        wng += wr[c] * wr[c] + wi[c] * wi[c];
                    }
                    /* Enforce white-noise gain ceiling; retry heavier loading if needed. */
                    if (wng > 2.0f || !isfinite(wng)) {
                        float load2 = (0.35f * tr > 1e-6f) ? (0.35f * tr) : 1e-6f;
                        if (solve_herm3(rnn, load2, dsp->steer_re[k], dsp->steer_im[k], u_re, u_im)) {
                            denom = 0.0f;
                            for (uint32_t c = 0u; c < 3u; c++) {
                                denom += dsp->steer_re[k][c] * u_re[c] + dsp->steer_im[k][c] * u_im[c];
                            }
                            if (denom > 1e-12f && isfinite(denom)) {
                                inv_d = 1.0f / denom;
                                wng = 0.0f;
                                for (uint32_t c = 0u; c < 3u; c++) {
                                    wr[c] = u_re[c] * inv_d;
                                    wi[c] = u_im[c] * inv_d;
                                    wng += wr[c] * wr[c] + wi[c] * wi[c];
                                }
                            }
                        }
                    }
                    if (wng <= 2.5f && isfinite(wng)) {
                        float br = 0.0f, bi = 0.0f;
                        for (uint32_t c = 0u; c < 3u; c++) {
                            float tr1, ti1;
                            c_mul_conj(xr[c], xi[c], wr[c], wi[c], &tr1, &ti1);
                            br += tr1;
                            bi += ti1;
                        }
                        if (isfinite(br) && isfinite(bi)) {
                            yr = br;
                            yi = bi;
                        }
                    }
                }
            }
        }

        /* Noise PSD tracking (smoothed periodogram + bidirectional Martin min-statistics) */
        float y_pow = yr * yr + yi * yi;
        dsp->p_smooth[k] = (dsp->hop_count == 0u)
                               ? y_pow
                               : (0.80f * dsp->p_smooth[k] + 0.20f * y_pow);
        float ps = dsp->p_smooth[k];
        if (ps < dsp->minstat_cur[k]) {
            dsp->minstat_cur[k] = ps;
        }
        if (rotate_minstat) {
            dsp->minstat_hist[dsp->minstat_win_idx][k] = dsp->minstat_cur[k];
            dsp->minstat_cur[k] = ps;
        }
        if (init_fast) {
            if (dsp->hop_count == 0u) {
                dsp->noise_psd[k] = (y_pow > 1e-10f) ? y_pow : 1e-10f;
            } else {
                dsp->noise_psd[k] = 0.85f * dsp->noise_psd[k] + 0.15f * y_pow;
            }
        } else {
            float min_val = dsp->minstat_cur[k];
            for (uint32_t w = 0u; w < completed_wins; w++) {
                float hw = dsp->minstat_hist[w][k];
                if (hw < min_val) {
                    min_val = hw;
                }
            }
            float est = (min_val < 1e5f) ? (min_val * 1.65f) : y_pow;
            if (y_pow < dsp->noise_psd[k]) {
                dsp->noise_psd[k] = 0.78f * dsp->noise_psd[k] + 0.22f * y_pow;
            } else {
                float a_up = (1.0f - spp_in) * 0.045f;
                dsp->noise_psd[k] = (1.0f - a_up) * dsp->noise_psd[k] + a_up * y_pow;
            }
            if (completed_wins >= 3u) {
                if (est > dsp->noise_psd[k] && !is_modulated) {
                    dsp->noise_psd[k] = 0.90f * dsp->noise_psd[k] + 0.10f * est;
                } else if (est > 1e-12f && dsp->noise_psd[k] > 3.5f * est) {
                    dsp->noise_psd[k] = 0.88f * dsp->noise_psd[k] + 0.12f * est;
                }
            }
            if (!is_modulated && dsp->steady_hops >= 48u && ps > dsp->noise_psd[k]) {
                dsp->noise_psd[k] = 0.96f * dsp->noise_psd[k] + 0.04f * ps;
            }
        }

        float gain = 1.0f;
        if (use_ns && k > 0u && k < bins - 1u) {
            float n_cur = dsp->noise_psd[k] + 1e-12f;
            float gamma = clampf(y_pow / n_cur, 0.0f, 1000.0f);
            float prev_g = dsp->prev_gain[k];
            float xi_dd = 0.98f * prev_g * prev_g * dsp->prev_gamma[k] +
                          0.02f * (gamma > 1.0f ? (gamma - 1.0f) : 0.0f);
            if (xi_dd < 1e-4f) {
                xi_dd = 1e-4f;
            }

            float v = (xi_dd / (1.0f + xi_dd)) * gamma;
            float g_lsa = (xi_dd / (1.0f + xi_dd)) * exp_half_e1(v);
            g_lsa = clampf(g_lsa, g_min, 1.0f);

            float snr_p = clampf((gamma - 1.35f) / 3.65f, 0.0f, 1.0f);
            float coh_p = (ch == 3u) ? clampf((coh - 0.30f) / 0.50f, 0.15f, 1.0f) : 1.0f;
            float spp = clampf(0.02f + 0.97f * snr_p * coh_p, 0.02f, 0.99f);

            float g_target = spp * g_lsa + (1.0f - spp) * g_min;
            g_target = clampf(g_target, g_min, 1.0f);

            /* Asymmetric temporal smoothing: snappy rise on speech onset, gentle decay. */
            if (g_target >= prev_g) {
                gain = 0.55f * g_target + 0.45f * prev_g;
            } else {
                gain = 0.22f * g_target + 0.78f * prev_g;
            }
            gain = clampf(gain, g_min, 1.0f);

            dsp->prev_gamma[k] = gamma;
        } else {
            dsp->prev_gamma[k] = 1.0f;
        }

        if (dsp->cfg.hpf_enabled && (k == 0u || k == bins - 1u)) {
            dsp->spec_re[k] = 0.0f;
            dsp->spec_im[k] = 0.0f;
            dsp->gain_buf[k] = 0.0f;
        } else {
            dsp->spec_re[k] = yr;
            dsp->spec_im[k] = yi;
            dsp->gain_buf[k] = gain;
        }

        float freq = (float)k * fs_bin;
        if (freq >= 200.0f && freq <= 4000.0f) {
            sum_coh += coh;
            sum_noise += dsp->noise_psd[k];
            sum_sig_pwr += y_pow;
            speech_bins++;
        }
    }

    /* Apply light 3-bin frequency smoothing to NS gain to curb musical noise. */
    for (uint32_t k = 0u; k < bins; k++) {
        float g = dsp->gain_buf[k];
        if (use_ns && k > 0u && k < bins - 1u) {
            g = 0.15f * dsp->gain_buf[k - 1u] + 0.70f * dsp->gain_buf[k] + 0.15f * dsp->gain_buf[k + 1u];
            g = clampf(g, g_min, 1.0f);
            dsp->prev_gain[k] = g;
        } else if (k > 0u && k < bins - 1u) {
            dsp->prev_gain[k] = 1.0f;
        }
        float yr = dsp->spec_re[k] * g;
        float yi = dsp->spec_im[k] * g;
        dsp->spec_re[k] = yr;
        dsp->spec_im[k] = yi;
        if (k > 0u && k < bins - 1u) {
            dsp->spec_re[n - k] = yr;
            dsp->spec_im[n - k] = -yi;
        }
        float freq = (float)k * fs_bin;
        if (freq >= 200.0f && freq <= 4000.0f) {
            sum_gr_db += lin_to_db(g > g_min ? g : g_min);
        }
    }

    if (rotate_minstat) {
        dsp->minstat_win_idx = (dsp->minstat_win_idx + 1u) % NTASI_MIC_DSP_MINSTAT_WINS;
    }

    /* Inverse FFT + sqrt(Hann) synthesis window + 50% overlap-add */
    fft_radix2(dsp, dsp->spec_re, dsp->spec_im, true);

    float avg_coh = (speech_bins > 0u) ? (sum_coh / (float)speech_bins) : 0.0f;
    float avg_gr_db = (speech_bins > 0u) ? (sum_gr_db / (float)speech_bins) : 0.0f;
    float avg_noise = (speech_bins > 0u) ? (sum_noise / (float)speech_bins) : 0.0f;
    float avg_sig = (speech_bins > 0u) ? (sum_sig_pwr / (float)speech_bins) : 0.0f;
    float speech_snr_db = pwr_to_db(avg_sig / (avg_noise + 1e-12f));

    bool raw_vad = (speech_snr_db > 6.5f) && ((ch < 3u) || (avg_coh > 0.45f)) && is_modulated;
    if (raw_vad) {
        if (dsp->vad_onset_hops < 8u) {
            dsp->vad_onset_hops++;
        }
    } else if (dsp->vad_onset_hops > 0u) {
        dsp->vad_onset_hops--;
    }
    bool vad = (dsp->vad_onset_hops >= 4u) && is_modulated;

    /* Compute pre-AGC frame RMS for speech-gated AGC */
    float out_pwr = 0.0f;
    for (uint32_t i = 0u; i < hop; i++) {
        float s = dsp->spec_re[i] * dsp->window[i] + dsp->ola_tail[i];
        dsp->out_queue[i] = s;
        out_pwr += s * s;
    }
    for (uint32_t i = 0u; i < hop; i++) {
        dsp->ola_tail[i] = dsp->spec_re[i + hop] * dsp->window[i + hop];
    }
    out_pwr /= (float)hop;
    float out_rms = sqrtf(out_pwr);

    if (dsp->cfg.agc_enabled && mode != NTASI_MIC_DSP_MODE_OFF) {
        if (vad && dsp->vad_onset_hops >= 6u && out_rms > 0.005f) {
            const float target_rms = 0.125f; /* -18 dBFS */
            float desired = clampf(target_rms / out_rms, 0.25118864f, 2.8183829f); /* -12..+9 dB */
            float alpha = (desired < dsp->agc_gain) ? 0.04f : 0.0035f;
            dsp->agc_gain = (1.0f - alpha) * dsp->agc_gain + alpha * desired;
        } else {
            dsp->agc_gain = 0.985f * dsp->agc_gain + 0.015f * 1.0f;
        }
    } else {
        dsp->agc_gain = 1.0f;
    }

    float final_pwr = 0.0f;
    for (uint32_t i = 0u; i < hop; i++) {
        float y = dsp->out_queue[i] * dsp->agc_gain;
        /* Soft-knee tanh peak limiter above 0.85f (ceiling < 0.985f). */
        float ay = fabsf(y);
        if (ay > 0.85f) {
            float lim = 0.85f + 0.13f * tanhf((ay - 0.85f) / 0.13f);
            y = (y < 0.0f) ? -lim : lim;
        }
        y = sanitize_f(y);
        dsp->out_queue[i] = y;
        final_pwr += y * y;
    }
    final_pwr /= (float)hop;

    dsp->out_read_pos = 0u;
    dsp->out_avail = hop;
    dsp->hop_count++;

    dsp->telemetry.output_rms_db = pwr_to_db(final_pwr);
    /* Scale FFT-bin noise PSD roughly back to time-domain RMS dBFS for intuitive telemetry. */
    dsp->telemetry.noise_floor_db = pwr_to_db(avg_noise / ((float)n * 0.1875f));
    dsp->telemetry.avg_gain_reduction_db = avg_gr_db;
    dsp->telemetry.spatial_coherence = avg_coh;
    dsp->telemetry.agc_gain_db = lin_to_db(dsp->agc_gain);
    dsp->telemetry.voice_active = vad ? 1u : 0u;
}

void ntasi_mic_dsp_process(struct ntasi_mic_dsp *dsp,
                           const float *in_interleaved, uint32_t in_channels,
                           float *out_interleaved, uint32_t out_channels,
                           uint32_t frames)
{
    if (dsp == NULL || out_interleaved == NULL || out_channels == 0u || frames == 0u) {
        return;
    }
    if (in_channels < 1u) {
        in_channels = 1u;
    }
    if (in_channels > NTASI_MIC_DSP_MAX_CHANNELS) {
        in_channels = NTASI_MIC_DSP_MAX_CHANNELS;
    }
    if (in_channels != dsp->in_channels) {
        dsp->in_channels = in_channels;
        ntasi_mic_dsp_reset(dsp);
    }

    const uint32_t hop = NTASI_MIC_DSP_HOP_SIZE;

    for (uint32_t f = 0u; f < frames; f++) {
        /* 1. Ingress sanitize + optional 80 Hz HPF per input channel */
        uint32_t slot = hop + dsp->in_pos;
        for (uint32_t c = 0u; c < in_channels; c++) {
            float x = (in_interleaved != NULL)
                          ? sanitize_f(in_interleaved[(size_t)f * in_channels + c])
                          : 0.0f;
            if (dsp->cfg.hpf_enabled) {
                x = sanitize_f(biquad_step(&dsp->hpf[c], x));
            }
            dsp->in_buf[c][slot] = x;
        }
        dsp->in_pos++;

        /* 2. Emit one queued processed sample (latency = 256 frames / 5.33 ms) */
        float sample = 0.0f;
        if (dsp->out_avail > 0u) {
            sample = dsp->out_queue[dsp->out_read_pos++];
            dsp->out_avail--;
        }
        for (uint32_t c = 0u; c < out_channels; c++) {
            out_interleaved[(size_t)f * out_channels + c] = sample;
        }

        /* 3. When a full hop accumulates, slide window and run STFT DSP */
        if (dsp->in_pos >= hop) {
            process_hop(dsp);
            for (uint32_t c = 0u; c < in_channels; c++) {
                memmove(dsp->in_buf[c], dsp->in_buf[c] + hop, hop * sizeof(float));
            }
            dsp->in_pos = 0u;
        }
    }

    dsp->telemetry.frames_processed += frames;
}
