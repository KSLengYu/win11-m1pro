/* SPDX-License-Identifier: MIT */
/* DCP model API (dcp-model.c): plain C types only, so the Windows-modelled
 * KMD translation unit links against it. */
#ifndef J813_PRESENT_RECOPY_DCP_MODEL_H
#define J813_PRESENT_RECOPY_DCP_MODEL_H
#include <stdint.h>
int dm_start(void);
void dm_dims(uint32_t *width, uint32_t *height, uint32_t *stride, uint32_t *pages, uint32_t *page_bytes);
/* The byte pattern of frame `seed` (the DCP checks scanned pages against it). */
void dm_fill(uint8_t *bytes, uint32_t pages, uint32_t seed);
int dm_map(const uint64_t *pages, uint8_t *const *hosts, uint32_t count, uint64_t *token, uint64_t *dva);
/* Present `token`; the DCP validates it holds frame `expected_seed`; its D590
 * is delivered delay_us of model time later. */
int dm_present(uint64_t token, uint32_t delay_us, uint32_t expected_seed, uint32_t *swap_id);
void dm_serve(uint32_t us);
int dm_event(uint32_t *swap_id, uint32_t *status);
uint64_t dm_current(void);
int dm_pending(void);
int dm_retired(uint64_t token, uint32_t *retired);
int dm_unmap(uint64_t token);
int dm_quiesce(void);
void dm_counts(unsigned *maps, unsigned *unmaps, unsigned *range_invalidates, unsigned *violations);
unsigned dm_finish(void);
#endif
