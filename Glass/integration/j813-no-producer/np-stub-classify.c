/* SPDX-License-Identifier: MIT */
/* A classifier that returns out-of-range kinds (7, then 0xffffffff): the gate
 * must clamp before it indexes J813NoProducerRefused[]. */
#include <stddef.h>
#include "agxw_unified_admission.h"
#include "agxw_unified_noprod.h"

uint32_t agxw_unified_np_classify(const uint8_t *cmd, uint32_t cmd_bytes, const uint8_t *priv,
                               uint32_t priv_bytes, uint32_t *declares_writes)
{
    static unsigned calls;

    (void)cmd; (void)cmd_bytes; (void)priv; (void)priv_bytes;
    if (declares_writes != NULL)
        *declares_writes = 0u;
    return calls++ == 0u ? 7u : 0xffffffffu;
}

uint32_t agxw_unified_np_gate_version(void) { return AGXW_UNIFIED_NP_GATE_VERSION; }
