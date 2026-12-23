/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../AppleMcaDspCore.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static void measure_tone(double freq_hz, double amp, double *out_w_db,
                         double *out_t_db, double *out_sum_db)
{
    struct ntasi_mca_dsp_state st;
    const size_t total = 24000u; /* 0.5 s */
    const size_t skip = 12000u;  /* discard transient */
    int32_t *in = (int32_t *)calloc(total * 2u, sizeof(int32_t));
    int32_t *out = (int32_t *)calloc(total * 6u, sizeof(int32_t));
    double in_sq = 0.0, w_sq = 0.0, t_sq = 0.0, s_sq = 0.0;
    size_t i;

    assert(in != NULL && out != NULL);
    assert(ntasi_mca_dsp_init(&st, 48000u) == NTASI_MCA_DSP_OK);

    for (i = 0; i < total; i++) {
        double v = amp * sin(2.0 * M_PI * freq_hz * (double)i / 48000.0);
        int32_t s = (int32_t)llround(v * 2147483647.0);
        in[i * 2u] = s;
        in[i * 2u + 1u] = s;
    }

    assert(ntasi_mca_dsp_process_stereo_to_6ch(&st, in, total, out, total * 6u) ==
           NTASI_MCA_DSP_OK);

    for (i = skip; i < total; i++) {
        double x = (double)in[i * 2u];
        double w = (double)out[i * 6u + 0u];
        double t = (double)out[i * 6u + 2u];
        double s = w + t;
        /* Verify duplicate woofer slot matches exactly. */
        assert(out[i * 6u + 0u] == out[i * 6u + 4u]);
        assert(out[i * 6u + 1u] == out[i * 6u + 5u]);
        in_sq += x * x;
        w_sq += w * w;
        t_sq += t * t;
        s_sq += s * s;
    }

    *out_w_db = 10.0 * log10(fmax(w_sq / in_sq, 1e-14));
    *out_t_db = 10.0 * log10(fmax(t_sq / in_sq, 1e-14));
    *out_sum_db = 10.0 * log10(fmax(s_sq / in_sq, 1e-14));

    free(in);
    free(out);
}

static void test_channel_isolation(void)
{
    struct ntasi_mca_dsp_state st;
    int32_t in[480 * 2];
    int32_t out[480 * 6];
    size_t i;

    assert(ntasi_mca_dsp_init(&st, 48000u) == NTASI_MCA_DSP_OK);
    for (i = 0; i < 480u; i++) {
        double v = 0.25 * sin(2.0 * M_PI * 1000.0 * (double)i / 48000.0);
        in[i * 2u] = (int32_t)llround(v * 2147483647.0);
        in[i * 2u + 1u] = 0;
    }
    assert(ntasi_mca_dsp_process_stereo_to_6ch(&st, in, 480u, out, 480u * 6u) ==
           NTASI_MCA_DSP_OK);
    for (i = 0; i < 480u; i++) {
        assert(out[i * 6u + 1u] == 0);
        assert(out[i * 6u + 3u] == 0);
        assert(out[i * 6u + 5u] == 0);
    }
}

static void test_frequency_response(void)
{
    double w_db, t_db, s_db;

    measure_tone(20.0, 0.25, &w_db, &t_db, &s_db);
    printf("dsp-test:   20 Hz  woofer=%+6.2f dB  tweeter=%+6.2f dB  sum=%+6.2f dB\n",
           w_db, t_db, s_db);
    assert(w_db <= -24.0);
    assert(t_db <= -80.0);

    measure_tone(150.0, 0.25, &w_db, &t_db, &s_db);
    printf("dsp-test:  150 Hz  woofer=%+6.2f dB  tweeter=%+6.2f dB  sum=%+6.2f dB\n",
           w_db, t_db, s_db);
    assert(w_db >= -2.0 && w_db <= 1.0);
    assert(t_db <= -50.0);

    measure_tone(1000.0, 0.25, &w_db, &t_db, &s_db);
    printf("dsp-test: 1000 Hz  woofer=%+6.2f dB  tweeter=%+6.2f dB  sum=%+6.2f dB\n",
           w_db, t_db, s_db);
    assert(w_db >= -7.5 && w_db <= -4.5);
    assert(t_db >= -7.5 && t_db <= -4.5);
    assert(s_db >= -1.0 && s_db <= 1.0);

    measure_tone(6000.0, 0.25, &w_db, &t_db, &s_db);
    printf("dsp-test: 6000 Hz  woofer=%+6.2f dB  tweeter=%+6.2f dB  sum=%+6.2f dB\n",
           w_db, t_db, s_db);
    assert(t_db >= -2.0 && t_db <= 1.0);
    assert(w_db <= -50.0);
}

static void test_limiter_and_extremes(void)
{
    struct ntasi_mca_dsp_state st;
    int32_t in[480 * 2];
    int32_t out[480 * 6];
    size_t i;

    assert(ntasi_mca_dsp_init(&st, 48000u) == NTASI_MCA_DSP_OK);
    for (i = 0; i < 480u; i++) {
        int32_t s = ((i & 1u) == 0u) ? INT32_MAX : INT32_MIN;
        in[i * 2u] = s;
        in[i * 2u + 1u] = -((i & 1u) == 0u ? INT32_MAX : (INT32_MIN + 1));
    }
    assert(ntasi_mca_dsp_process_stereo_to_6ch(&st, in, 480u, out, 480u * 6u) ==
           NTASI_MCA_DSP_OK);
    for (i = 0; i < 480u; i++) {
        assert(llabs((long long)out[i * 6u + 0u]) <= 2040109465LL);
        assert(llabs((long long)out[i * 6u + 2u]) <= 1825361100LL);
    }
}

static void test_fir_validation(void)
{
    struct ntasi_mca_dsp_state st;
    int32_t bad_taps[3] = { NTASI_MCA_DSP_Q31_ONE, NTASI_MCA_DSP_Q31_ONE, 1 };
    int32_t good_taps[3] = { 0x20000000, 0x40000000, 0x20000000 }; /* sum = 1.0 */
    int32_t in[64 * 2];
    int32_t out[64 * 6];
    size_t i;

    assert(ntasi_mca_dsp_init(&st, 44100u) == NTASI_MCA_DSP_ERR_RATE);
    assert(ntasi_mca_dsp_init(&st, 48000u) == NTASI_MCA_DSP_OK);
    assert(ntasi_mca_dsp_set_fir(&st, false, good_taps, 0u) == NTASI_MCA_DSP_ERR_FIR);
    assert(ntasi_mca_dsp_set_fir(&st, false, good_taps, NTASI_MCA_DSP_MAX_FIR_TAPS + 1u) ==
           NTASI_MCA_DSP_ERR_FIR);
    assert(ntasi_mca_dsp_set_fir(&st, true, bad_taps, 3u) == NTASI_MCA_DSP_ERR_FIR);
    assert(ntasi_mca_dsp_set_fir(&st, false, good_taps, 3u) == NTASI_MCA_DSP_OK);

    memset(in, 0, sizeof(in));
    in[0] = 0x20000000;
    in[1] = 0x20000000;
    assert(ntasi_mca_dsp_process_stereo_to_6ch(&st, in, 64u, out, 64u * 6u) ==
           NTASI_MCA_DSP_OK);
    /* Verify FIR didn't zero the signal. */
    {
        int any = 0;
        for (i = 0; i < 64u; i++) {
            if (out[i * 6u] != 0) {
                any = 1;
                break;
            }
        }
        assert(any == 1);
    }
}

int main(void)
{
    test_channel_isolation();
    test_frequency_response();
    test_limiter_and_extremes();
    test_fir_validation();
    printf("apple-mca-dsp: all tests passed\n");
    return 0;
}
