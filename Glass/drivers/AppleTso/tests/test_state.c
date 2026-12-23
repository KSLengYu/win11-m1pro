/* SPDX-License-Identifier: MIT */
/* Host ASan/UBSan tests for AppleTsoState.h */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../AppleTsoState.h"

static size_t to_u16(const char *ascii, uint16_t *out, size_t max_chars) {
    size_t n = 0;
    while (ascii[n] != '\0' && n < max_chars) {
        out[n] = (uint16_t)(unsigned char)ascii[n];
        n++;
    }
    return n;
}

static void test_handle_sessions(void) {
    APPLE_TSO_STATE s;
    apple_tso_state_init(&s, 1);

    uint32_t h1 = 0, h2 = 0;
    /* 0 -> 1 enables TSO */
    assert(apple_tso_state_handle_acquire(&s, &h1) == APPLE_TSO_TRANSITION_ENABLE);
    assert(h1 == 1 && s.HandleSessions == 1 && s.EffectiveTso == 1);
    assert(s.TotalTransitionsOn == 1 && s.TotalTransitionsOff == 0);

    /* Duplicate acquire on same handle is idempotent */
    assert(apple_tso_state_handle_acquire(&s, &h1) == APPLE_TSO_TRANSITION_NONE);
    assert(s.HandleSessions == 1);

    /* Second handle acquire: already ON -> no HW transition */
    assert(apple_tso_state_handle_acquire(&s, &h2) == APPLE_TSO_TRANSITION_NONE);
    assert(h2 == 1 && s.HandleSessions == 2 && s.EffectiveTso == 1);

    /* First handle exits/crashes -> still 1 active, stays ON */
    assert(apple_tso_state_handle_release(&s, &h1) == APPLE_TSO_TRANSITION_NONE);
    assert(h1 == 0 && s.HandleSessions == 1 && s.EffectiveTso == 1);

    /* Duplicate release (e.g. explicit release + IRP_MJ_CLEANUP) is idempotent */
    assert(apple_tso_state_handle_release(&s, &h1) == APPLE_TSO_TRANSITION_NONE);
    assert(s.HandleSessions == 1);

    /* Last handle closes -> 1 -> 0 disables TSO */
    assert(apple_tso_state_handle_release(&s, &h2) == APPLE_TSO_TRANSITION_DISABLE);
    assert(h2 == 0 && s.HandleSessions == 0 && s.EffectiveTso == 0);
    assert(s.TotalTransitionsOn == 1 && s.TotalTransitionsOff == 1);
}

static void test_auto_pids_and_manual_overlap(void) {
    APPLE_TSO_STATE s;
    apple_tso_state_init(&s, 1);

    uint32_t h1 = 0;
    /* Auto PID 100 starts -> ON */
    assert(apple_tso_state_auto_add(&s, 100) == APPLE_TSO_TRANSITION_ENABLE);
    assert(s.AutoSessions == 1 && s.EffectiveTso == 1);

    /* Duplicate PID 100 ignored */
    assert(apple_tso_state_auto_add(&s, 100) == APPLE_TSO_TRANSITION_NONE);
    assert(s.AutoSessions == 1);

    /* PID 0 ignored */
    assert(apple_tso_state_auto_add(&s, 0) == APPLE_TSO_TRANSITION_NONE);
    assert(apple_tso_state_auto_remove(&s, 0) == APPLE_TSO_TRANSITION_NONE);

    /* Explicit handle session joins while auto PID 100 is running */
    assert(apple_tso_state_handle_acquire(&s, &h1) == APPLE_TSO_TRANSITION_NONE);
    assert(s.HandleSessions == 1 && s.AutoSessions == 1);

    /* Manual pin ON while sessions active */
    assert(apple_tso_state_set_manual(&s, 1) == APPLE_TSO_TRANSITION_NONE);

    /* Auto PID 100 exits -> stays ON (h1 + manual) */
    assert(apple_tso_state_auto_remove(&s, 100) == APPLE_TSO_TRANSITION_NONE);
    assert(s.AutoSessions == 0 && s.EffectiveTso == 1);

    /* Unknown PID exit is a no-op */
    assert(apple_tso_state_auto_remove(&s, 9999) == APPLE_TSO_TRANSITION_NONE);

    /* Handle session closes -> stays ON (manual pin) */
    assert(apple_tso_state_handle_release(&s, &h1) == APPLE_TSO_TRANSITION_NONE);
    assert(s.EffectiveTso == 1);

    /* Manual pin OFF -> now 0 -> DISABLE */
    assert(apple_tso_state_set_manual(&s, 0) == APPLE_TSO_TRANSITION_DISABLE);
    assert(s.EffectiveTso == 0);
}

static void test_auto_table_overflow_and_clear(void) {
    APPLE_TSO_STATE s;
    apple_tso_state_init(&s, 1);

    for (uint64_t i = 1; i <= APPLE_TSO_MAX_AUTO_PIDS; i++) {
        APPLE_TSO_TRANSITION tr = apple_tso_state_auto_add(&s, i * 4);
        assert(tr == (i == 1 ? APPLE_TSO_TRANSITION_ENABLE : APPLE_TSO_TRANSITION_NONE));
    }
    assert(s.AutoSessions == APPLE_TSO_MAX_AUTO_PIDS);
    assert(s.AutoTableOverflow == 0);

    /* 65th PID overflows cleanly without corruption */
    assert(apple_tso_state_auto_add(&s, 999999) == APPLE_TSO_TRANSITION_NONE);
    assert(s.AutoTableOverflow == 1);
    assert(s.AutoSessions == APPLE_TSO_MAX_AUTO_PIDS);

    /* Clear all disables TSO cleanly */
    assert(apple_tso_state_auto_clear_all(&s) == APPLE_TSO_TRANSITION_DISABLE);
    assert(s.AutoSessions == 0 && s.EffectiveTso == 0);
}

static void test_layers_token_matcher(void) {
    uint16_t buf[256];
    size_t n;

    n = to_u16("~ ARM64SINGLECORESPECIFIC", buf, 256);
    assert(apple_tso_layers_has_token_u16(buf, n, "ARM64SINGLECORESPECIFIC") == 1);

    n = to_u16("~ RUNASADMIN arm64singlecorespecific HIGHDPIAWARE", buf, 256);
    assert(apple_tso_layers_has_token_u16(buf, n, "ARM64SINGLECORESPECIFIC") == 1);

    /* Partial/prefix/suffix must NOT match */
    n = to_u16("~ ARM64SINGLECORESPECIFIC_EXTRA", buf, 256);
    assert(apple_tso_layers_has_token_u16(buf, n, "ARM64SINGLECORESPECIFIC") == 0);

    n = to_u16("~ NOTARM64SINGLECORESPECIFIC", buf, 256);
    assert(apple_tso_layers_has_token_u16(buf, n, "ARM64SINGLECORESPECIFIC") == 0);

    n = to_u16("~ ARM64SINGLECORE", buf, 256);
    assert(apple_tso_layers_has_token_u16(buf, n, "ARM64SINGLECORESPECIFIC") == 0);

    /* Embedded NUL stops parsing safely */
    n = to_u16("~ HIGHDPIAWARE", buf, 256);
    buf[n++] = 0;
    size_t n2 = to_u16("ARM64SINGLECORESPECIFIC", buf + n, 256 - n);
    assert(apple_tso_layers_has_token_u16(buf, n + n2, "ARM64SINGLECORESPECIFIC") == 0);

    /* Empty / NULL safe */
    assert(apple_tso_layers_has_token_u16(NULL, 10, "ARM64SINGLECORESPECIFIC") == 0);
    assert(apple_tso_layers_has_token_u16(buf, 0, "ARM64SINGLECORESPECIFIC") == 0);
}

int main(void) {
    test_handle_sessions();
    test_auto_pids_and_manual_overlap();
    test_auto_table_overflow_and_clear();
    test_layers_token_matcher();
    puts("PASS AppleTsoState tests");
    return 0;
}
