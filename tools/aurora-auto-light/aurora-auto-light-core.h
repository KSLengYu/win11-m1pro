/* SPDX-License-Identifier: MIT */
/*
 * aurora-auto-light-core.h - Portable zero-dependency auto-brightness and
 * keyboard-backlight control logic for MacBookPro18,1 (J316s).
 */
#ifndef AURORA_AUTO_LIGHT_CORE_H_
#define AURORA_AUTO_LIGHT_CORE_H_

#include <math.h>
#include <stdint.h>

#define AURORA_AL_SCREEN_MIN_PCT   10
#define AURORA_AL_SCREEN_MAX_PCT   100
#define AURORA_AL_SCREEN_DEADBAND  3
#define AURORA_AL_SCREEN_MAX_STEP  3
#define AURORA_AL_MANUAL_DELTA     2
#define AURORA_AL_BIAS_MIN         (-40)
#define AURORA_AL_BIAS_MAX         40
#define AURORA_AL_DC_OFFSET_DEFAULT (-8)
#define AURORA_AL_DC_OFFSET_MIN    (-30)
#define AURORA_AL_DC_OFFSET_MAX    0
#define AURORA_AL_EMA_TAU_MS       2000.0f

#define AURORA_AL_KBD_ON_LUX       18.0f
#define AURORA_AL_KBD_OFF_LUX      32.0f
#define AURORA_AL_KBD_RAMP_LUX     20.0f
#define AURORA_AL_KBD_MAX_LEVEL    160
#define AURORA_AL_KBD_MIN_ON_LEVEL 48

#define AURORA_AL_LID_CLOSED_CENTIDEG 1000u /* < 10.00 deg */

typedef struct _AURORA_AUTO_LIGHT_STATE {
    int   initialized;
    float emaLogLux;
    int   hasAppliedScreen;
    int   lastAppliedScreenPct;
    int   screenBiasPct;
    int   hasPowerState;
    int   lastOnBattery;
    int   prevKbdOn;
    int   hasAppliedKbd;
    int   lastAppliedKbd;
} AURORA_AUTO_LIGHT_STATE;

typedef struct _AURORA_AUTO_LIGHT_INPUT {
    int      alsValid;
    float    lux;
    uint32_t dtMs;

    int      hingeValid;
    uint32_t hingeCentiDeg;

    int      screenValid;
    int      currentScreenPct;

    int      kbdValid;
    int      currentKbd;
    uint32_t kbdMax;

    int      enableScreen;
    int      enableKbd;
    int      snap; /* If non-zero, skip max-step clamp (for one-shot CLI). */
    int      onBattery;
    int      dcOffsetPct;

    int      manualMode;       /* Non-zero bypasses ALS curves (night / fixed manual). */
    int      manualScreenPct;  /* Clamped to 0..100 when manualMode != 0. */
    int      manualKbdLevel;   /* Clamped to 0..kbdMax when manualMode != 0. */
} AURORA_AUTO_LIGHT_INPUT;

typedef struct _AURORA_AUTO_LIGHT_OUTPUT {
    int   lidClosed;
    float smoothLux;
    int   rawScreenTargetPct;
    int   screenTargetPct;
    int   screenChanged;
    int   biasChanged;
    int   kbdTarget;
    int   kbdChanged;
} AURORA_AUTO_LIGHT_OUTPUT;

static inline int aurora_al_clamp_int(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline int aurora_auto_light_lux_to_screen_pct(float lux)
{
    if (lux <= 1.0f)
        return AURORA_AL_SCREEN_MIN_PCT;
    if (lux >= 8000.0f)
        return AURORA_AL_SCREEN_MAX_PCT;
    float logMax = log10f(8000.0f);
    float t = log10f(lux) / logMax;
    int pct = (int)lroundf((float)AURORA_AL_SCREEN_MIN_PCT +
                           t * (float)(AURORA_AL_SCREEN_MAX_PCT - AURORA_AL_SCREEN_MIN_PCT));
    return aurora_al_clamp_int(pct, AURORA_AL_SCREEN_MIN_PCT, AURORA_AL_SCREEN_MAX_PCT);
}

static inline int aurora_auto_light_lux_to_kbd(float lux, int prevKbdOn)
{
    int wantOn = prevKbdOn ? (lux <= AURORA_AL_KBD_OFF_LUX) : (lux < AURORA_AL_KBD_ON_LUX);
    if (!wantOn)
        return 0;
    if (lux <= 0.0f)
        return AURORA_AL_KBD_MAX_LEVEL;
    if (lux >= AURORA_AL_KBD_RAMP_LUX)
        return AURORA_AL_KBD_MIN_ON_LEVEL;
    float t = lux / AURORA_AL_KBD_RAMP_LUX;
    int lvl = (int)lroundf((float)AURORA_AL_KBD_MAX_LEVEL -
                           t * (float)(AURORA_AL_KBD_MAX_LEVEL - AURORA_AL_KBD_MIN_ON_LEVEL));
    return aurora_al_clamp_int(lvl, AURORA_AL_KBD_MIN_ON_LEVEL, AURORA_AL_KBD_MAX_LEVEL);
}

static inline void aurora_auto_light_step(AURORA_AUTO_LIGHT_STATE *st,
                                          const AURORA_AUTO_LIGHT_INPUT *in,
                                          AURORA_AUTO_LIGHT_OUTPUT *out)
{
    out->lidClosed = 0;
    out->smoothLux = in->lux;
    out->rawScreenTargetPct = in->currentScreenPct;
    out->screenTargetPct = in->currentScreenPct;
    out->screenChanged = 0;
    out->biasChanged = 0;
    out->kbdTarget = in->currentKbd;
    out->kbdChanged = 0;

    if (in->manualMode) {
        if (in->hingeValid && in->hingeCentiDeg < AURORA_AL_LID_CLOSED_CENTIDEG) {
            out->lidClosed = 1;
        }
        if (in->enableScreen && in->screenValid) {
            int desired = aurora_al_clamp_int(in->manualScreenPct, 0, AURORA_AL_SCREEN_MAX_PCT);
            out->rawScreenTargetPct = desired;
            out->screenTargetPct = desired;
            out->screenChanged = (desired != in->currentScreenPct);
            st->lastAppliedScreenPct = desired;
            st->hasAppliedScreen = 1;
        }
        if (in->enableKbd && in->kbdValid) {
            int kbdMax = (in->kbdMax > 0u) ? (int)in->kbdMax : 255;
            int lvl = out->lidClosed ? 0 : aurora_al_clamp_int(in->manualKbdLevel, 0, kbdMax);
            st->prevKbdOn = (lvl > 0) ? 1 : 0;
            out->kbdTarget = lvl;
            if (!st->hasAppliedKbd || lvl != in->currentKbd) {
                out->kbdChanged = (lvl != in->currentKbd);
                st->lastAppliedKbd = lvl;
                st->hasAppliedKbd = 1;
            }
        }
        return;
    }

    if (in->hingeValid && in->hingeCentiDeg < AURORA_AL_LID_CLOSED_CENTIDEG) {
        out->lidClosed = 1;
        if (in->enableKbd && in->kbdValid && in->currentKbd != 0) {
            out->kbdTarget = 0;
            out->kbdChanged = 1;
            st->lastAppliedKbd = 0;
            st->hasAppliedKbd = 1;
        }
        st->prevKbdOn = 0;
        return;
    }

    if (!in->alsValid)
        return;

    int powerChanged = (st->hasPowerState && st->lastOnBattery != (in->onBattery ? 1 : 0));
    st->hasPowerState = 1;
    st->lastOnBattery = in->onBattery ? 1 : 0;

    /* Detect manual screen brightness override before applying new ALS target.
     * On an AC<->DC transition tick, sync baseline instead of polluting bias. */
    if (in->enableScreen && in->screenValid && st->hasAppliedScreen) {
        if (powerChanged) {
            st->lastAppliedScreenPct = in->currentScreenPct;
        } else {
            int diff = in->currentScreenPct - st->lastAppliedScreenPct;
            if (diff >= AURORA_AL_MANUAL_DELTA || diff <= -AURORA_AL_MANUAL_DELTA) {
                int newBias = aurora_al_clamp_int(
                    st->screenBiasPct + diff, AURORA_AL_BIAS_MIN, AURORA_AL_BIAS_MAX);
                if (newBias != st->screenBiasPct) {
                    st->screenBiasPct = newBias;
                    out->biasChanged = 1;
                }
                st->lastAppliedScreenPct = in->currentScreenPct;
            }
        }
    }

    float clampedLux = (in->lux < 0.5f) ? 0.5f : in->lux;
    float logLux = log10f(clampedLux);
    if (!st->initialized) {
        st->emaLogLux = logLux;
        st->initialized = 1;
    } else {
        float dt = (in->dtMs > 0u) ? (float)in->dtMs : 500.0f;
        float alpha = 1.0f - expf(-dt / AURORA_AL_EMA_TAU_MS);
        if (alpha < 0.0f) alpha = 0.0f;
        if (alpha > 1.0f) alpha = 1.0f;
        st->emaLogLux += alpha * (logLux - st->emaLogLux);
    }

    float smoothLux = powf(10.0f, st->emaLogLux);
    out->smoothLux = smoothLux;

    if (in->enableScreen && in->screenValid) {
        int basePct = aurora_auto_light_lux_to_screen_pct(smoothLux);
        int powerOffset = in->onBattery
            ? aurora_al_clamp_int(in->dcOffsetPct, AURORA_AL_DC_OFFSET_MIN, AURORA_AL_DC_OFFSET_MAX)
            : 0;
        int desired = aurora_al_clamp_int(
            basePct + powerOffset + st->screenBiasPct, AURORA_AL_SCREEN_MIN_PCT, AURORA_AL_SCREEN_MAX_PCT);
        out->rawScreenTargetPct = desired;

        int delta = desired - in->currentScreenPct;
        if (delta >= AURORA_AL_SCREEN_DEADBAND || delta <= -AURORA_AL_SCREEN_DEADBAND) {
            int nextPct = desired;
            if (!in->snap) {
                if (delta > AURORA_AL_SCREEN_MAX_STEP)
                    nextPct = in->currentScreenPct + AURORA_AL_SCREEN_MAX_STEP;
                else if (delta < -AURORA_AL_SCREEN_MAX_STEP)
                    nextPct = in->currentScreenPct - AURORA_AL_SCREEN_MAX_STEP;
            }
            nextPct = aurora_al_clamp_int(nextPct, AURORA_AL_SCREEN_MIN_PCT, AURORA_AL_SCREEN_MAX_PCT);
            out->screenTargetPct = nextPct;
            out->screenChanged = (nextPct != in->currentScreenPct);
            st->lastAppliedScreenPct = nextPct;
            st->hasAppliedScreen = 1;
        } else if (!st->hasAppliedScreen) {
            st->lastAppliedScreenPct = in->currentScreenPct;
            st->hasAppliedScreen = 1;
        }
    }

    if (in->enableKbd && in->kbdValid) {
        int kbdMax = (in->kbdMax > 0u) ? (int)in->kbdMax : 255;
        int lvl = aurora_auto_light_lux_to_kbd(smoothLux, st->prevKbdOn);
        lvl = aurora_al_clamp_int(lvl, 0, kbdMax);
        st->prevKbdOn = (lvl > 0) ? 1 : 0;
        out->kbdTarget = lvl;
        if (!st->hasAppliedKbd || lvl != in->currentKbd) {
            out->kbdChanged = (lvl != in->currentKbd);
            st->lastAppliedKbd = lvl;
            st->hasAppliedKbd = 1;
        }
    }
}

#endif /* AURORA_AUTO_LIGHT_CORE_H_ */
