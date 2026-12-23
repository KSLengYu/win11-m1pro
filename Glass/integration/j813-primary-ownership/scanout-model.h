/* SPDX-License-Identifier: MIT */
/* Stage E (blocker 1): the DCP side of the standard-primary scanout E2E.
 * Implemented by scanout-model.c on the actual J813 session and scanout cores
 * with the AppleDisplay simulated DCP (tests/AppleDisplayDirectSessionCoreTests.c);
 * plain C types only, so the KMD side (standard-scanout-e2e.c) links against it
 * from its own Windows-modeled translation unit. */
#ifndef SCANOUT_MODEL_H
#define SCANOUT_MODEL_H
#include <stdint.h>
int sm_start(void);
uint32_t sm_pages_per_surface(void);
/* Register the producer's pages for slot 0/1 with the byte pattern the DCP
 * must find in them (ext_word(seed, page, word)); maps their host memory. */
int sm_register(int slot, const uint64_t *pages, uint8_t *const *hosts, uint32_t count, uint32_t seed);
int sm_map(int slot, uint64_t *token);
/* Present with the D590 of this swap delivered after delay_us of model time. */
int sm_present(uint64_t token, uint32_t delay_us, uint32_t *swap_id);
void sm_serve(uint32_t us);
int sm_event(uint32_t *swap_id, uint32_t *status);
uint64_t sm_current(void);
int sm_pending(void);
int sm_retired(uint64_t token, uint32_t *retired);
int sm_unmap(uint64_t token);
/* Violations of the DCP model (wrong pages or bytes scanned, whole-stream
 * SID0 flush, iBoot state touched); 0 when clean. */
unsigned sm_finish(void);
#endif
