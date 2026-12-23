/* SPDX-License-Identifier: MIT */
#ifndef G17TC_SHA256_H
#define G17TC_SHA256_H
/* Standalone FIPS 180-4 SHA-256. No libc: usable in the CRT-free Windows
 * client and in the host test. (agxw_g17_sha256 lives in agxw_agx3_job.c,
 * which would pull the whole job core into the client.) */
#include <stddef.h>
#include <stdint.h>

struct g17tc_sha256 {
    uint32_t h[8];
    uint64_t bytes;
    uint8_t block[64];
    uint32_t fill;
};

void g17tc_sha256_init(struct g17tc_sha256 *s);
void g17tc_sha256_update(struct g17tc_sha256 *s, const void *data, size_t size);
void g17tc_sha256_final(struct g17tc_sha256 *s, uint8_t out[32]);
void g17tc_sha256(const void *data, size_t size, uint8_t out[32]);

/* Known-answer self test ("", "abc", the 448-bit vector). 0 on success,
 * otherwise the 1-based index of the failing vector. */
int g17tc_sha256_selftest(void);

#endif
