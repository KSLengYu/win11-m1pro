/* SPDX-License-Identifier: MIT */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "aurora-auto-light-core.h"

static int g_Run = 0;
static int g_Fail = 0;

static void check(int cond, const char *msg)
{
    g_Run++;
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        g_Fail++;
    }
}

int main(void)
{
    /* 1. Curve monotonicity & endpoints */
    check(aurora_auto_light_lux_to_screen_pct(0.0f) == 10, "screen min at 0 lux");
    check(aurora_auto_light_lux_to_screen_pct(1.0f) == 10, "screen min at 1 lux");
    check(aurora_auto_light_lux_to_screen_pct(8000.0f) == 100, "screen max at 8000 lux");
    check(aurora_auto_light_lux_to_screen_pct(50000.0f) == 100, "screen clamped above 8000 lux");
    int prev = 0;
    const float samples[] = { 0.5f, 1.0f, 5.0f, 20.0f, 50.0f, 150.0f, 500.0f, 2000.0f, 8000.0f };
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
        int v = aurora_auto_light_lux_to_screen_pct(samples[i]);
        check(v >= prev, "screen curve monotonic non-decreasing");
        prev = v;
    }

    /* 2. Keyboard backlight ramp & hysteresis */
    check(aurora_auto_light_lux_to_kbd(0.0f, 0) == 160, "kbd full at 0 lux");
    check(aurora_auto_light_lux_to_kbd(10.0f, 0) > 48 && aurora_auto_light_lux_to_kbd(10.0f, 0) < 160,
          "kbd mid ramp at 10 lux");
    check(aurora_auto_light_lux_to_kbd(20.0f, 0) == 0, "kbd stays off at 20 lux when previously off");
    check(aurora_auto_light_lux_to_kbd(20.0f, 1) == 48, "kbd stays on at 48 at 20 lux when previously on");
    check(aurora_auto_light_lux_to_kbd(30.0f, 1) == 48, "kbd stays on at 30 lux (hysteresis)");
    check(aurora_auto_light_lux_to_kbd(33.0f, 1) == 0, "kbd turns off above 32 lux");

    /* 3. EMA smoothing & smooth screen ramping (max 3%/step) */
    AURORA_AUTO_LIGHT_STATE st;
    AURORA_AUTO_LIGHT_INPUT in;
    AURORA_AUTO_LIGHT_OUTPUT out;
    memset(&st, 0, sizeof(st));
    memset(&in, 0, sizeof(in));
    in.alsValid = 1;
    in.lux = 100.0f;
    in.dtMs = 500u;
    in.screenValid = 1;
    in.currentScreenPct = 30;
    in.kbdValid = 1;
    in.currentKbd = 100;
    in.kbdMax = 255u;
    in.enableScreen = 1;
    in.enableKbd = 1;

    aurora_auto_light_step(&st, &in, &out);
    check(out.rawScreenTargetPct > 45 && out.rawScreenTargetPct < 65, "100 lux raw target ~56%");
    check(out.screenChanged == 1 && out.screenTargetPct == 33, "screen ramps max +3% per step");
    check(out.kbdChanged == 1 && out.kbdTarget == 0, "kbd turns off at 100 lux");

    /* Step multiple times at 100 lux to converge */
    for (int i = 0; i < 20; ++i) {
        in.currentScreenPct = out.screenTargetPct;
        in.currentKbd = out.kbdTarget;
        aurora_auto_light_step(&st, &in, &out);
    }
    int diff = out.rawScreenTargetPct - in.currentScreenPct;
    if (diff < 0) diff = -diff;
    check(diff < AURORA_AL_SCREEN_DEADBAND, "converges within deadband");
    check(out.screenChanged == 0, "no hunting inside deadband");

    /* 4. Manual override bias preservation */
    int targetBefore = out.rawScreenTargetPct;
    in.currentScreenPct = st.lastAppliedScreenPct + 15; /* user raises brightness +15% */
    aurora_auto_light_step(&st, &in, &out);
    check(st.screenBiasPct == 15, "manual +15% override updates bias");
    check(out.biasChanged == 1, "manual override flags biasChanged");
    check(out.rawScreenTargetPct == targetBefore + 15 || out.rawScreenTargetPct == 100,
          "target shifts up by manual bias");
    check(out.screenChanged == 0, "does not fight user right after manual adjustment");

    /* Clamping manual bias at +40 */
    in.currentScreenPct = st.lastAppliedScreenPct + 35;
    aurora_auto_light_step(&st, &in, &out);
    check(st.screenBiasPct == AURORA_AL_BIAS_MAX, "manual bias clamped at +40");
    check(out.biasChanged == 1, "clamped bias update flags biasChanged");
    in.currentScreenPct = st.lastAppliedScreenPct + 10;
    aurora_auto_light_step(&st, &in, &out);
    check(st.screenBiasPct == AURORA_AL_BIAS_MAX, "bias stays clamped at +40");
    check(out.biasChanged == 0, "unchanged clamped bias does not flag biasChanged");

    /* 5. AC/DC curve offset & transition safety */
    memset(&st, 0, sizeof(st));
    memset(&in, 0, sizeof(in));
    in.alsValid = 1;
    in.lux = 100.0f;
    in.dtMs = 500u;
    in.screenValid = 1;
    in.currentScreenPct = 56;
    in.enableScreen = 1;
    in.onBattery = 0;
    in.dcOffsetPct = AURORA_AL_DC_OFFSET_DEFAULT;
    aurora_auto_light_step(&st, &in, &out);
    int acTarget = out.rawScreenTargetPct;
    check(st.screenBiasPct == 0 && out.biasChanged == 0, "AC baseline leaves bias at 0");

    /* Switch to DC with a different brightness value: must NOT pollute bias */
    in.onBattery = 1;
    in.currentScreenPct = acTarget - 10;
    aurora_auto_light_step(&st, &in, &out);
    check(st.screenBiasPct == 0 && out.biasChanged == 0, "AC->DC transition does not pollute bias");
    check(out.rawScreenTargetPct == acTarget + AURORA_AL_DC_OFFSET_DEFAULT, "DC applies -8% offset");

    /* Switch back to AC: restores AC target cleanly without polluting bias */
    in.onBattery = 0;
    in.currentScreenPct = out.rawScreenTargetPct + 12;
    aurora_auto_light_step(&st, &in, &out);
    check(st.screenBiasPct == 0 && out.biasChanged == 0, "DC->AC transition does not pollute bias");
    check(out.rawScreenTargetPct == acTarget, "AC restores un-offset target");

    /* DC offset clamps to min 10% at low lux */
    memset(&st, 0, sizeof(st));
    in.lux = 1.0f;
    in.onBattery = 1;
    in.currentScreenPct = 10;
    aurora_auto_light_step(&st, &in, &out);
    check(out.rawScreenTargetPct == AURORA_AL_SCREEN_MIN_PCT, "DC offset clamped to min 10%");

    /* Pre-loaded bias shifts target immediately on first step */
    memset(&st, 0, sizeof(st));
    st.screenBiasPct = 12;
    in.lux = 100.0f;
    in.onBattery = 0;
    in.currentScreenPct = 50;
    aurora_auto_light_step(&st, &in, &out);
    check(out.rawScreenTargetPct == acTarget + 12, "pre-loaded bias shifts initial target");

    /* EMA step jump should be smoothed gradually */
    in.lux = 4000.0f;
    in.dtMs = 500u;
    float logBefore = st.emaLogLux;
    aurora_auto_light_step(&st, &in, &out);
    check(st.emaLogLux > logBefore && st.emaLogLux < log10f(4000.0f), "EMA moves gradually toward jump");

    /* 6. Lid-closed guard */
    in.hingeValid = 1;
    in.hingeCentiDeg = 500u; /* 5.00 deg closed */
    in.currentScreenPct = 60;
    in.kbdValid = 1;
    in.enableKbd = 1;
    in.currentKbd = 120;
    aurora_auto_light_step(&st, &in, &out);
    check(out.lidClosed == 1, "detects lid closed");
    check(out.screenChanged == 0, "leaves screen untouched when lid closed");
    check(out.kbdChanged == 1 && out.kbdTarget == 0, "turns off kbd when lid closed");

    /* 7. Night / manual override mode */
    memset(&st, 0, sizeof(st));
    memset(&in, 0, sizeof(in));
    in.alsValid = 1;
    in.lux = 500.0f; /* bright room, would normally push screen high */
    in.screenValid = 1;
    in.currentScreenPct = 58;
    in.kbdValid = 1;
    in.currentKbd = 120;
    in.kbdMax = 255u;
    in.enableScreen = 1;
    in.enableKbd = 1;
    in.manualMode = 1;
    in.manualScreenPct = 0;
    in.manualKbdLevel = 0;
    aurora_auto_light_step(&st, &in, &out);
    check(out.screenChanged == 1 && out.screenTargetPct == 0, "night-on forces screen to 0%");
    check(out.kbdChanged == 1 && out.kbdTarget == 0, "night-on forces kbd to 0");
    check(out.biasChanged == 0, "night-on does not pollute manual bias");

    /* Already at 0/0: stays quiet */
    in.currentScreenPct = 0;
    in.currentKbd = 0;
    aurora_auto_light_step(&st, &in, &out);
    check(out.screenChanged == 0 && out.kbdChanged == 0, "night-on steady at 0/0");

    /* Manual mid values + clamping */
    in.manualScreenPct = 150;
    in.manualKbdLevel = 300;
    aurora_auto_light_step(&st, &in, &out);
    check(out.screenTargetPct == 100 && out.screenChanged == 1, "manual screen clamps to 100%");
    check(out.kbdTarget == 255 && out.kbdChanged == 1, "manual kbd clamps to kbdMax");

    /* Manual mode with lid closed still zeros kbd while keeping screen */
    in.hingeValid = 1;
    in.hingeCentiDeg = 500u;
    in.manualScreenPct = 12;
    in.manualKbdLevel = 80;
    in.currentScreenPct = 0;
    in.currentKbd = 80;
    aurora_auto_light_step(&st, &in, &out);
    check(out.lidClosed == 1, "manual mode detects lid closed");
    check(out.screenTargetPct == 12 && out.screenChanged == 1, "manual screen applies with lid closed");
    check(out.kbdTarget == 0 && out.kbdChanged == 1, "lid closed forces kbd off in manual mode");

    /* Returning to AUTO resumes ALS curve */
    in.hingeValid = 0;
    in.manualMode = 0;
    in.currentScreenPct = 0;
    in.snap = 1;
    aurora_auto_light_step(&st, &in, &out);
    check(out.screenTargetPct > 50 && out.screenChanged == 1, "AUTO mode resumes ALS curve");

    printf("aurora-auto-light-tests: %d/%d passed (%d failed)\n", g_Run - g_Fail, g_Run, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
