/* SPDX-License-Identifier: MIT */
/*
 * Replay a persisted AgxwRefusalRecord (0.19.18.0,
 * drivers/AppleAgxWddm/FAILURE-MODES-refusal-evidence.md D2-D3) through the
 * production check and reproduce it byte for byte.
 *
 * The record's command bytes (8-byte cmd_header + payload) go through
 * agxw_g17_job_check_command: the same translate_to and five comparisons
 * agxw_g17_job_submit runs (site JOB_SUBMIT) or open's translate (site
 * JOB_OPEN), on a zeroed job whose parameters hold the recorded retained
 * width, height, layers, utile_config and tib_blocks. The client VM is the
 * only input the bytes do not carry: the oracle answers every covers() query
 * "mapped" except the recorded refused one. The record is then rebuilt with
 * the production filler (agxw_g17_refusal_record_fill) from the bytes, the
 * replayed evidence and the recorded origin, and must equal the input.
 *
 * The command bytes are in the record only when the boot had the driver-key
 * REG_DWORD AgxwPersistRefusedPayload = 1 (FAILURE-MODES-refusal-evidence.md
 * L2); without them there is nothing to replay (exit 4).
 *
 * usage: replay-refusal <record.bin>
 * exit: 0 reproduced; 1 not reproduced; 2 not a record, or its bytes do not
 *       hash to its SHA-256; 3 truncated (not replayable); 4 no command bytes
 *       (the payload switch was off on that boot).
 * stdout: one JSON object.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agxw_agx3_job.h"
#include "agxw_agx3_refusal.h"

struct oracle
{
    int refused;
    uint64_t address, size;
    int write;
    uint32_t calls, refusals;
};

static int oracle_covers(void *context, uint64_t va, uint64_t size, int write)
{
    struct oracle *o = (struct oracle *)context;
    o->calls++;
    if (o->refused && va == o->address && size == o->size && write == o->write)
    {
        o->refusals++;
        return 0;
    }
    return 1;
}

static void hex(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        printf("%02x", p[i]);
}

static const char *const fields[] = {
    "magic", "version", "size", "site", "command_bytes", "captured_bytes", "flags",
    "persist_attempts"};

int main(int argc, char **argv)
{
    static struct agxw_g17_refusal_record in, out;
    struct agxw_g17_refusal_origin origin;
    struct agxw_g17_job_refusal evidence;
    struct agxw_g17_job *job;
    struct oracle oracle;
    uint8_t digest[32];
    size_t n;
    FILE *f;
    int status, diff = -1;

    if (argc != 2 || (f = fopen(argv[1], "rb")) == NULL)
    {
        printf("{\"result\": \"unreadable\"}\n");
        return 2;
    }
    n = fread(&in, 1, sizeof(in), f);
    if (n != sizeof(in) || fgetc(f) != EOF || in.magic != AGXW_G17_REFUSAL_MAGIC ||
        in.version != AGXW_G17_REFUSAL_VERSION || in.size != sizeof(in) ||
        in.captured_bytes > AGXW_G17_REFUSAL_BYTES || in.captured_bytes > in.command_bytes)
    {
        fclose(f);
        printf("{\"result\": \"not_a_record\", \"bytes\": %zu}\n", n);
        return 2;
    }
    fclose(f);
    if ((in.flags & AGXW_G17_REFUSAL_PAYLOAD) == 0u)
    {
        printf("{\"result\": \"payload_not_persisted\", \"command_bytes\": %u, \"hint\": "
               "\"set REG_DWORD AgxwPersistRefusedPayload=1 in the driver key and reproduce\"}\n",
               in.command_bytes);
        return 4;
    }
    if ((in.flags & AGXW_G17_REFUSAL_TRUNCATED) != 0u || in.captured_bytes != in.command_bytes)
    {
        printf("{\"result\": \"truncated\", \"command_bytes\": %u, \"captured_bytes\": %u}\n",
               in.command_bytes, in.captured_bytes);
        return 3;
    }
    agxw_g17_sha256(in.bytes, in.captured_bytes, digest);
    if (memcmp(digest, in.sha256, 32) != 0)
    {
        printf("{\"result\": \"sha256_mismatch\", \"recorded\": \"");
        hex(in.sha256, 32);
        printf("\", \"bytes\": \"");
        hex(digest, 32);
        printf("\"}\n");
        return 2;
    }
    if (in.captured_bytes < AGXW_G17_REFUSAL_HEADER_BYTES ||
        (uint32_t)(in.bytes[2] | (in.bytes[3] << 8)) != in.captured_bytes - AGXW_G17_REFUSAL_HEADER_BYTES)
    {
        printf("{\"result\": \"not_a_record\", \"reason\": \"cmd_header.size disagrees\"}\n");
        return 2;
    }

    job = calloc(1, sizeof(*job));
    if (job == NULL)
        return 2;
    job->parameters.width = (uint32_t)in.retained[0];
    job->parameters.height = (uint32_t)in.retained[1];
    job->parameters.layers = (uint16_t)in.retained[2];
    job->parameters.utile_config = in.retained[3];
    job->parameters.tib_blocks = in.retained[4];
    memset(&oracle, 0, sizeof(oracle));
    oracle.refused = in.range_refused != 0u;
    oracle.address = in.range_address;
    oracle.size = in.range_size;
    oracle.write = in.range_access != AGXW_G17_GPU_READ;
    status = agxw_g17_job_check_command(job, in.bytes + AGXW_G17_REFUSAL_HEADER_BYTES,
                                        in.captured_bytes - AGXW_G17_REFUSAL_HEADER_BYTES,
                                        in.site == AGXW_G17_REFUSAL_SITE_SUBMIT, oracle_covers, &oracle,
                                        &evidence);

    memset(&origin, 0, sizeof(origin));
    origin.site = in.site, origin.generation = in.generation, origin.fence = in.fence;
    origin.vm_slot = in.vm_slot, origin.ttbat_context = in.ttbat_context;
    origin.context_id = in.context_id, origin.ordinal = in.ordinal;
    origin.first_generation = in.first_generation, origin.handoff = in.handoff;
    origin.process_ordinal = in.process_ordinal, origin.owner_pid = in.owner_pid;
    origin.keep_payload = 1u;
    origin.interrupt_time = in.interrupt_time;
    agxw_g17_refusal_record_fill(&out, in.bytes, in.captured_bytes, &evidence, &origin);
    out.persist_attempts = in.persist_attempts; /* the flush's, not the check's */
    for (size_t i = 0; i < sizeof(in); i++)
        if (((const uint8_t *)&in)[i] != ((const uint8_t *)&out)[i])
        {
            diff = (int)i;
            break;
        }

    printf("{\"result\": \"%s\", \"first_difference\": %d, \"check_status\": %d, "
           "\"translate_status\": %d, \"step\": %u, \"job_check\": %u, \"field\": %lld, "
           "\"value\": %llu, \"covers_calls\": %u, \"oracle_calls\": %u, \"oracle_refusals\": %u, "
           "\"range_refused\": %u, \"range_address\": %llu, \"range_size\": %llu, "
           "\"mismatch\": %u, \"mismatch_mask\": %u, \"retained\": [%llu, %llu, %llu, %llu, %llu], "
           "\"command\": [%llu, %llu, %llu, %llu, %llu], \"site\": %u, \"sha256\": \"",
           diff < 0 ? "reproduced" : "not_reproduced", diff, status, out.translate_status, out.step,
           out.job_check, out.field == AGXW_G17_REFUSAL_NO_FIELD ? -1LL : (long long)out.field,
           (unsigned long long)out.value, out.covers_calls, oracle.calls, oracle.refusals,
           out.range_refused, (unsigned long long)out.range_address,
           (unsigned long long)out.range_size, out.mismatch, out.mismatch_mask,
           (unsigned long long)out.retained[0], (unsigned long long)out.retained[1],
           (unsigned long long)out.retained[2], (unsigned long long)out.retained[3],
           (unsigned long long)out.retained[4], (unsigned long long)out.command[0],
           (unsigned long long)out.command[1], (unsigned long long)out.command[2],
           (unsigned long long)out.command[3], (unsigned long long)out.command[4], out.site);
    hex(in.sha256, 32);
    printf("\"");
    if (diff >= 0 && (size_t)diff < 8u * sizeof(uint32_t))
        printf(", \"difference_in\": \"%s\"", fields[diff / 4]);
    else if (diff >= 0)
        printf(", \"difference_at_offset\": \"0x%x\"", diff);
    printf("}\n");
    free(job);
    return diff < 0 && status == in.job_status ? 0 : 1;
}
