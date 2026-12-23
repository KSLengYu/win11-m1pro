/* SPDX-License-Identifier: MIT */
/* Stage E, section C: the no-GPU-producer gate's own export (the kind
 * classifier is declared in agxw_unified_admission.h). */
#ifndef AGXW_UNIFIED_NOPROD_H
#define AGXW_UNIFIED_NOPROD_H
#include <stdint.h>
#if defined(__cplusplus)
extern "C" {
#endif
/* 'NP01'. The admission records it; a build without core/agxw_unified_noprod.c
 * fails to link, so the state cannot be set without the gate. */
#define AGXW_UNIFIED_NP_GATE_VERSION 0x4e503031u
uint32_t agxw_unified_np_gate_version(void);
/* NO_PRODUCER journal entries: where bit set when the admission had recorded
 * J813NoGpuProducer (the gate refuses for the unified owner either way). */
#define AGXW_UNIFIED_NP_WHERE_STATE_SET 0x200u
/* First-draw experiment: a NO_PRODUCER entry with this where bit and status 0
 * is not a refusal: it marks the first submit the AgxwFirstDrawLift lift
 * let through (once per G17 session). */
#define AGXW_UNIFIED_NP_WHERE_LIFTED 0x400u
#if defined(__cplusplus)
}
#endif
#endif
