/* SPDX-License-Identifier: MIT */
/*
 * Pure C11 fixed-point 2-way LR4 crossover (1000 Hz) + BW4 subsonic HPF
 * (45 Hz) + FIR + peak/excursion limiter for 6-speaker output at 48 kHz.
 * Zero float/double, zero WDK, portable 64x64->128 multiply.
 */

#include "AppleMcaDspCore.h"

/* Exact Q2.30 biquad coefficients for fs = 48000 Hz (RBJ audio EQ cookbook). */
static const struct ntasi_mca_dsp_biquad_coef kSubsonic45HzBw4[2] = {
    { 1067920812, -2135841624, 1067920812, -2135823097, 1062118327 },
    { 1071317569, -2142635138, 1071317569, -2142616552, 1068911900 },
};

static const struct ntasi_mca_dsp_biquad_coef kLr41000HzLpf = {
    4204909, 8409818, 4204909, -1949207645, 892285457,
};

static const struct ntasi_mca_dsp_biquad_coef kLr41000HzHpf = {
    978808732, -1957617463, 978808732, -1949207645, 892285457,
};

/* Peak limiter constants at 48 kHz. */
#define NTASI_MCA_DSP_LIM_ATT_Q30         43819987   /* ~0.5 ms attack */
#define NTASI_MCA_DSP_LIM_REL_Q30         447299     /* ~50 ms release */
#define NTASI_MCA_DSP_WOOFER_CEIL_I32     2040109465 /* 0.95 FS */
#define NTASI_MCA_DSP_TWEETER_CEIL_I32    1825361100 /* 0.85 FS */

/* Portable signed (int64_t * int64_t) >> shift via 64x64->128 multiply. */
static int64_t dsp_mul_shift(int64_t a, int64_t b, unsigned int shift)
{
    bool neg = false;
    uint64_t ua, ub;
    uint64_t a_lo, a_hi, b_lo, b_hi;
    uint64_t p0, p1, p2, p3;
    uint64_t mid1, mid2, lo, hi;
    uint64_t mag;

    if (a < 0) {
        neg = !neg;
        ua = (uint64_t)(-(a + 1)) + 1u;
    } else {
        ua = (uint64_t)a;
    }
    if (b < 0) {
        neg = !neg;
        ub = (uint64_t)(-(b + 1)) + 1u;
    } else {
        ub = (uint64_t)b;
    }

    a_lo = ua & 0xFFFFFFFFu;
    a_hi = ua >> 32;
    b_lo = ub & 0xFFFFFFFFu;
    b_hi = ub >> 32;

    p0 = a_lo * b_lo;
    p1 = a_lo * b_hi;
    p2 = a_hi * b_lo;
    p3 = a_hi * b_hi;

    mid1 = (p0 >> 32) + (p1 & 0xFFFFFFFFu) + (p2 & 0xFFFFFFFFu);
    mid2 = (p1 >> 32) + (p2 >> 32) + (mid1 >> 32);
    lo = (p0 & 0xFFFFFFFFu) | (mid1 << 32);
    hi = p3 + mid2;

    if (shift == 0u) {
        mag = lo;
    } else if (shift < 64u) {
        mag = (hi << (64u - shift)) | (lo >> shift);
    } else if (shift < 128u) {
        mag = hi >> (shift - 64u);
    } else {
        mag = 0u;
    }

    if (mag > (uint64_t)INT64_MAX) {
        return neg ? INT64_MIN : INT64_MAX;
    }
    return neg ? -(int64_t)mag : (int64_t)mag;
}

static int64_t dsp_mul_q30(int64_t x, int32_t coef_q30)
{
    return dsp_mul_shift(x, (int64_t)coef_q30, 30u);
}

static int32_t dsp_clamp_i32(int64_t x)
{
    if (x > (int64_t)INT32_MAX) {
        return INT32_MAX;
    }
    if (x < (int64_t)INT32_MIN) {
        return INT32_MIN;
    }
    return (int32_t)x;
}

static int64_t dsp_biquad_step(const struct ntasi_mca_dsp_biquad_coef *c,
                               struct ntasi_mca_dsp_biquad_state *s,
                               int64_t x)
{
    /* Transposed Direct Form II in Q1.47 (16 guard bits below sample LSB). */
    int64_t y = dsp_mul_q30(x, c->b0) + s->z1;
    s->z1 = dsp_mul_q30(x, c->b1) - dsp_mul_q30(y, c->a1) + s->z2;
    s->z2 = dsp_mul_q30(x, c->b2) - dsp_mul_q30(y, c->a2);
    return y;
}

static void dsp_fir_init_identity(struct ntasi_mca_dsp_fir_state *f)
{
    uint32_t i;

    for (i = 0; i < NTASI_MCA_DSP_MAX_FIR_TAPS; i++) {
        f->taps[i] = 0;
        f->hist[i] = 0;
    }
    f->taps[0] = NTASI_MCA_DSP_Q31_ONE;
    f->len = 1u;
    f->pos = 0u;
}

static void dsp_fir_reset(struct ntasi_mca_dsp_fir_state *f)
{
    uint32_t i;

    for (i = 0; i < NTASI_MCA_DSP_MAX_FIR_TAPS; i++) {
        f->hist[i] = 0;
    }
    f->pos = 0u;
}

static int32_t dsp_fir_step(struct ntasi_mca_dsp_fir_state *f, int32_t x)
{
    uint32_t k;
    uint32_t idx;
    int64_t acc = 0;

    if (f->len <= 1u && f->taps[0] == NTASI_MCA_DSP_Q31_ONE) {
        return x;
    }

    f->hist[f->pos] = x;
    idx = f->pos;
    for (k = 0; k < f->len; k++) {
        int64_t prod = (int64_t)f->hist[idx] * (int64_t)f->taps[k];
        acc += (prod >> 31);
        if (idx == 0u) {
            idx = f->len - 1u;
        } else {
            idx--;
        }
    }

    f->pos++;
    if (f->pos >= f->len) {
        f->pos = 0u;
    }
    return dsp_clamp_i32(acc);
}

static int32_t dsp_limiter_step(struct ntasi_mca_dsp_limiter *l, int32_t x)
{
    uint64_t mag = (x < 0) ? ((uint64_t)(-(int64_t)x)) : (uint64_t)x;
    int32_t target_q30 = NTASI_MCA_DSP_Q30_ONE;
    int64_t diff;
    int32_t alpha;
    int64_t out;

    if (mag > (uint64_t)l->ceiling && mag > 0u) {
        uint64_t num = ((uint64_t)l->ceiling << 30);
        uint64_t g = num / mag;
        if (g > (uint64_t)NTASI_MCA_DSP_Q30_ONE) {
            g = (uint64_t)NTASI_MCA_DSP_Q30_ONE;
        }
        target_q30 = (int32_t)g;
    }

    diff = (int64_t)target_q30 - (int64_t)l->gain_q30;
    alpha = (target_q30 < l->gain_q30) ? l->att_alpha : l->rel_alpha;
    l->gain_q30 = (int32_t)((int64_t)l->gain_q30 + dsp_mul_q30(diff, alpha));

    /* Instant hard-clip guard when a sudden transient outruns the attack. */
    if (target_q30 < l->gain_q30) {
        l->gain_q30 = target_q30;
    }
    if (l->gain_q30 < 0) {
        l->gain_q30 = 0;
    }
    if (l->gain_q30 > NTASI_MCA_DSP_Q30_ONE) {
        l->gain_q30 = NTASI_MCA_DSP_Q30_ONE;
    }

    out = dsp_mul_q30((int64_t)x, l->gain_q30);
    if (out > (int64_t)l->ceiling) {
        out = (int64_t)l->ceiling;
    } else if (out < -(int64_t)l->ceiling) {
        out = -(int64_t)l->ceiling;
    }
    return dsp_clamp_i32(out);
}

static void dsp_chan_reset(struct ntasi_mca_dsp_chan *ch)
{
    int i;

    for (i = 0; i < 2; i++) {
        ch->sub_hpf[i].z1 = 0;
        ch->sub_hpf[i].z2 = 0;
        ch->lpf[i].z1 = 0;
        ch->lpf[i].z2 = 0;
        ch->hpf[i].z1 = 0;
        ch->hpf[i].z2 = 0;
    }
    dsp_fir_reset(&ch->woofer_fir);
    dsp_fir_reset(&ch->tweeter_fir);
    ch->woofer_lim.gain_q30 = NTASI_MCA_DSP_Q30_ONE;
    ch->tweeter_lim.gain_q30 = NTASI_MCA_DSP_Q30_ONE;
}

int ntasi_mca_dsp_init(struct ntasi_mca_dsp_state *st, uint32_t sample_rate)
{
    uint32_t c;

    if (st == NULL) {
        return NTASI_MCA_DSP_ERR_ARGUMENT;
    }
    if (sample_rate != NTASI_MCA_DSP_SAMPLE_RATE) {
        return NTASI_MCA_DSP_ERR_RATE;
    }

    st->sample_rate = sample_rate;
    for (c = 0; c < NTASI_MCA_DSP_CHANNELS; c++) {
        struct ntasi_mca_dsp_chan *ch = &st->ch[c];

        dsp_fir_init_identity(&ch->woofer_fir);
        dsp_fir_init_identity(&ch->tweeter_fir);

        ch->woofer_lim.ceiling = NTASI_MCA_DSP_WOOFER_CEIL_I32;
        ch->woofer_lim.att_alpha = NTASI_MCA_DSP_LIM_ATT_Q30;
        ch->woofer_lim.rel_alpha = NTASI_MCA_DSP_LIM_REL_Q30;

        ch->tweeter_lim.ceiling = NTASI_MCA_DSP_TWEETER_CEIL_I32;
        ch->tweeter_lim.att_alpha = NTASI_MCA_DSP_LIM_ATT_Q30;
        ch->tweeter_lim.rel_alpha = NTASI_MCA_DSP_LIM_REL_Q30;

        dsp_chan_reset(ch);
    }
    st->initialised = true;
    return NTASI_MCA_DSP_OK;
}

void ntasi_mca_dsp_reset(struct ntasi_mca_dsp_state *st)
{
    uint32_t c;

    if (st == NULL || !st->initialised) {
        return;
    }
    for (c = 0; c < NTASI_MCA_DSP_CHANNELS; c++) {
        dsp_chan_reset(&st->ch[c]);
    }
}

int ntasi_mca_dsp_set_fir(struct ntasi_mca_dsp_state *st, bool is_tweeter,
                          const int32_t *taps_q31, uint32_t tap_count)
{
    uint64_t l1 = 0u;
    uint32_t i;
    uint32_t c;

    if (st == NULL || !st->initialised || taps_q31 == NULL) {
        return NTASI_MCA_DSP_ERR_ARGUMENT;
    }
    if (tap_count == 0u || tap_count > NTASI_MCA_DSP_MAX_FIR_TAPS) {
        return NTASI_MCA_DSP_ERR_FIR;
    }

    for (i = 0; i < tap_count; i++) {
        int32_t t = taps_q31[i];
        uint64_t mag = (t < 0) ? ((uint64_t)(-(int64_t)t)) : (uint64_t)t;
        l1 += mag;
        if (l1 > NTASI_MCA_DSP_FIR_MAX_L1) {
            return NTASI_MCA_DSP_ERR_FIR;
        }
    }

    for (c = 0; c < NTASI_MCA_DSP_CHANNELS; c++) {
        struct ntasi_mca_dsp_fir_state *f =
            is_tweeter ? &st->ch[c].tweeter_fir : &st->ch[c].woofer_fir;
        for (i = 0; i < NTASI_MCA_DSP_MAX_FIR_TAPS; i++) {
            f->taps[i] = (i < tap_count) ? taps_q31[i] : 0;
            f->hist[i] = 0;
        }
        f->len = tap_count;
        f->pos = 0u;
    }
    return NTASI_MCA_DSP_OK;
}

int ntasi_mca_dsp_process_stereo_to_6ch(struct ntasi_mca_dsp_state *st,
                                        const int32_t *in, size_t frames,
                                        int32_t *out, size_t out_capacity)
{
    size_t f;

    if (st == NULL || !st->initialised || in == NULL || out == NULL) {
        return NTASI_MCA_DSP_ERR_ARGUMENT;
    }
    if (frames > (size_t)-1 / NTASI_MCA_DSP_OUT_CHANNELS) {
        return NTASI_MCA_DSP_ERR_CAPACITY;
    }
    if (out_capacity < frames * NTASI_MCA_DSP_OUT_CHANNELS) {
        return NTASI_MCA_DSP_ERR_CAPACITY;
    }

    for (f = 0; f < frames; f++) {
        int32_t w_out[2];
        int32_t t_out[2];
        uint32_t c;
        size_t base = f * NTASI_MCA_DSP_OUT_CHANNELS;

        for (c = 0; c < NTASI_MCA_DSP_CHANNELS; c++) {
            struct ntasi_mca_dsp_chan *ch = &st->ch[c];
            int64_t x = (int64_t)in[f * 2u + c] * (int64_t)65536;
            int64_t w = x;
            int64_t t = x;
            int32_t ws, ts;

            /* Woofer: BW4 45 Hz subsonic HPF -> LR4 1000 Hz LPF -> FIR -> limiter. */
            w = dsp_biquad_step(&kSubsonic45HzBw4[0], &ch->sub_hpf[0], w);
            w = dsp_biquad_step(&kSubsonic45HzBw4[1], &ch->sub_hpf[1], w);
            w = dsp_biquad_step(&kLr41000HzLpf, &ch->lpf[0], w);
            w = dsp_biquad_step(&kLr41000HzLpf, &ch->lpf[1], w);
            ws = dsp_clamp_i32((w + 32768) / 65536);
            ws = dsp_fir_step(&ch->woofer_fir, ws);
            w_out[c] = dsp_limiter_step(&ch->woofer_lim, ws);

            /* Tweeter: LR4 1000 Hz HPF -> FIR -> limiter. */
            t = dsp_biquad_step(&kLr41000HzHpf, &ch->hpf[0], t);
            t = dsp_biquad_step(&kLr41000HzHpf, &ch->hpf[1], t);
            ts = dsp_clamp_i32((t + 32768) / 65536);
            ts = dsp_fir_step(&ch->tweeter_fir, ts);
            t_out[c] = dsp_limiter_step(&ch->tweeter_lim, ts);
        }

        /* Slot order: LW1=0, RW1=1, LT=2, RT=3, LW2=4, RW2=5. */
        out[base + 0u] = w_out[0];
        out[base + 1u] = w_out[1];
        out[base + 2u] = t_out[0];
        out[base + 3u] = t_out[1];
        out[base + 4u] = w_out[0];
        out[base + 5u] = w_out[1];
    }

    return NTASI_MCA_DSP_OK;
}
