/* SPDX-License-Identifier: MIT */
/* Reuse exact production-DDI bring-up and kernel/firmware model. */
#define REPLAY_BASELINE 1
#define AgxwReplayMain UnusedPagingReplayMain
#include "../agx-wddm-g17-paging/replay.c"
#undef AgxwReplayMain
#undef REPLAY_BASELINE
#include "agxw_memory.h"
#include "replay-cases.c"
void AgxwReplayMain(void)
{
    kx_say("G17 shared aperture actual-DDI replay; modeled kernel, no GPU execution\n");
    bring_up();
    run_shared_cases();
    {
        const struct agxw_g17_ddi_journal *j = journal();
        if (j != NULL)
            (void)kx_write_file("journal.bin", j, sizeof(*j));
        /* The persisted registry, as name=type:hex lines, for the receipt. */
        static char buf[1u << 20];
        size_t n = 0;
        for (ULONG i = 0; i < kx_value_count && n + 9000 < sizeof(buf); i++) {
            struct kx_value *v = &kx_values[i];
            if (v->preset)
                continue;
            for (ULONG k = 0; v->name[k]; k++)
                buf[n++] = (char)v->name[k];
            buf[n++] = '=';
            buf[n++] = v->type == REG_DWORD ? 'd' : 'b';
            buf[n++] = ':';
            for (ULONG k = 0; k < v->size && n + 3 < sizeof(buf); k++) {
                buf[n++] = "0123456789abcdef"[v->data[k] >> 4];
                buf[n++] = "0123456789abcdef"[v->data[k] & 15];
            }
            buf[n++] = '\n';
        }
        (void)kx_write_file("registry.txt", buf, n);
    }
    kx_say("registry writes=");
    kx_dec(kx_registry_writes);
    kx_say(" locked=");
    kx_dec(kx_registry_writes_locked);
    kx_say(" flushes=");
    kx_dec(kx_registry_flushes);
    kx_say("\n");
    check(kx_registry_writes_locked == 0, "no registry write with DeviceLock held");
    kx_say("checks=");
    kx_dec(checks);
    kx_say(" failures=");
    kx_dec(failures);
    kx_say("\n");
    kx_say(failures ? "RESULT FAIL\n" : "RESULT PASS\n");
    kx_exit(failures ? 1 : 0);
}
