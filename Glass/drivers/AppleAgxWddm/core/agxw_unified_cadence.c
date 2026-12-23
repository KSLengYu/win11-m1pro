/* SPDX-License-Identifier: MIT */
/*
 * Stage E, blocker 4 (cadence), FULL-NO-PRODUCER-FAILURES.md FP21. WDK-free.
 *
 * The unified owner's vsync is a nominal timer, not a physical raster edge
 * (an accepted limit). What can be checked is that the timer's interval is
 * the refresh of the mode the driver reports. The exact interval in 100 ns
 * units is 10^7 / refresh_hz = 10^10 / refresh_millihz; a 100 ns timer can
 * hold it only to the nearest step, so a period within one 100 ns step of
 * the exact value is accepted:
 *     |period_100ns * refresh_millihz - 10^10| <= refresh_millihz.
 * (60 Hz: exact 166666.67, so 166666 and 166667 pass and 166668 does not;
 * the display core rounds to the nearest, 166667.) The product of two
 * 32-bit values fits in 64 bits. Zero in either input is refused.
 */
#include "agxw_unified_admission.h"

int agxw_unified_cadence_matches(uint32_t period_100ns, uint32_t refresh_millihz)
{
    const uint64_t exact_scaled = UINT64_C(10000000000); /* 10^10 */
    uint64_t scaled;
    uint64_t delta;

    if (period_100ns == 0u || refresh_millihz == 0u)
        return 0;
    scaled = (uint64_t)period_100ns * (uint64_t)refresh_millihz;
    delta = scaled > exact_scaled ? scaled - exact_scaled : exact_scaled - scaled;
    return delta <= (uint64_t)refresh_millihz;
}
