/* SPDX-License-Identifier: MIT */
/*
 * J813 GET_PARAMS through the D3DKMT winsys, end to end on the host.
 *
 * The 616 parameter bytes come from the KMD's own builder
 * (drivers/AppleAgxWddm/core/agxw_agx3_params.c) for the measured J813 identity
 * the agx-wddm-g17-params suite publishes as its artifact (ID_VERSION
 * 0x0B022000, revision 0x20 = C0; one die, one cluster of 10 cores, mask
 * 0x3ff). They are read back at the offsets of Mesa cd05d39's
 * drm_asahi_params_global, as the winsys reads the escape payload, and then
 * drive the Mesa winsys core
 * (src/asahi/lib/agx_d3dkmt_core.c) through what the first real run does:
 * adapter recognition, the user VA layout, VM_CREATE's reservations, the
 * device-open binds of the zero and scratch pages at 4 GiB (agx_open_device),
 * queue creation, a USC-window bind and a submit whose read set names the
 * zero page and a USC-window buffer. The KMD publishes Linux e50ba38's M5
 * window (vm_start 0x4000, vm_kernel_min_size 512 MiB), so every address here
 * is the one Mesa binds on Linux.
 *
 * Built and run by run-host-tests.sh against MESA_SOURCE and this tree's
 * contract core.
 */
#include "agx_abi.h"
#include "agx_d3dkmt_core.h"
#include "agx_m5_va.h"
#include "agxw_agx3_params.h"
#include "agxw_profile.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static int failures;
static int checks;

#define CHECK(cond)                                                            \
   do {                                                                        \
      checks++;                                                                \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* drm_asahi_params_global offsets in Mesa cd05d39 (asahi_drm.h), which the
 * KMD struct static_asserts field by field. */
enum {
   P_FEATURES = 0,
   P_GENERATION = 8,
   P_VARIANT = 12,
   P_REVISION = 16,
   P_CHIP = 20,
   P_VM_START = 552,
   P_VM_END = 560,
   P_VM_KERNEL_MIN = 568,
   P_MAX_COMMANDS = 576,
   P_USC_GENERATION = 592,
   P_HAL_GENERATION = 596,
};

static uint32_t
u32_at(const uint8_t *b, size_t off)
{
   uint32_t v;
   memcpy(&v, b + off, sizeof(v));
   return v;
}

static uint64_t
u64_at(const uint8_t *b, size_t off)
{
   uint64_t v;
   memcpy(&v, b + off, sizeof(v));
   return v;
}

int
main(void)
{
   /* 1. The bytes, as the KMD produces them. */
   const struct agxw_g17_params_identity measured = {
      .id_version = 0x0B022000u,
      .id_counts_1 = 0x0011010Au,
      .core_masks = {0x3FFu, 0u, 0u},
   };
   struct agxw_g17_params_global kmd;
   CHECK(agxw_g17_params_build(&measured,
                               agxw_profile_lookup(AGXW_PROFILE_J813),
                               &kmd) == AGXW_G17_PARAMS_OK);
   CHECK(sizeof(kmd) == AGX_D3DKMT_PARAMS_GLOBAL_SIZE);
   uint8_t bytes[AGX_D3DKMT_PARAMS_GLOBAL_SIZE];
   memcpy(bytes, &kmd, sizeof(bytes));

   const uint64_t features = u64_at(bytes, P_FEATURES);
   const uint32_t generation = u32_at(bytes, P_GENERATION);
   const uint32_t variant = u32_at(bytes, P_VARIANT);
   const uint32_t revision = u32_at(bytes, P_REVISION);
   const uint32_t chip = u32_at(bytes, P_CHIP);
   const uint64_t vm_start = u64_at(bytes, P_VM_START);
   const uint64_t vm_end = u64_at(bytes, P_VM_END);
   const uint64_t vm_kernel_min = u64_at(bytes, P_VM_KERNEL_MIN);
   CHECK(generation == 17 && variant == 'G' && chip == 0x8142);
   CHECK(u32_at(bytes, P_USC_GENERATION) == 3);
   CHECK(u32_at(bytes, P_HAL_GENERATION) == 300);
   CHECK(u32_at(bytes, P_MAX_COMMANDS) == 1);
   CHECK((features & ~(AGX_D3DKMT_SUPPORTED_FEATURES |
                       AGX_D3DKMT_G17_SUPPORTED_FEATURES)) == 0);
   /* Linux e50ba38 m5/drm.rs user_range and file.rs VM_KERNEL_MIN_SIZE. */
   CHECK(vm_start == UINT64_C(0x4000) &&
         vm_end == (UINT64_C(1) << 42) - UINT64_C(0x8000) &&
         vm_kernel_min == UINT64_C(0x20000000));

   /* 2. Adapter recognition: identity and GET_PARAMS agree. */
   struct agxw_adapter_identity blob, id;
   struct agx_d3dkmt_policy policy;
   /* The header AppleAgxWddm.c sets at adapter start, then the device
    * fields the G17 path fills from the published params. */
   memset(&blob, 0, sizeof(blob));
   blob.magic = AGXW_ADAPTER_IDENTITY_MAGIC;
   blob.version = AGXW_ADAPTER_IDENTITY_VERSION;
   blob.struct_size = sizeof(blob);
   blob.contract_version = AGXW_CONTRACT_VERSION;
   blob.submit_private_max_version = AGXW_SUBMIT_PRIVATE_VERSION;
   agxw_g17_params_identity_fill(&kmd, &blob);
   CHECK(agx_d3dkmt_parse_identity(&blob, sizeof(blob), &policy, &id) ==
         AGX_D3DKMT_OK);
   CHECK(agx_d3dkmt_params_match_identity(&id, chip, generation, variant,
                                          revision));

   /* 3. The user VA layout the winsys checks everything against. */
   CHECK(agxw_va_layout_from_params(generation, vm_start, vm_end,
                                    vm_kernel_min, &policy.layout) == 0);
   CHECK(policy.layout.internal_start == UINT64_C(0x1000400000) &&
         policy.layout.internal_end == UINT64_C(0x1800000000));

   /* 4. VM_CREATE, with the shader base and driver range agx_open_device()
    * derives for G17G from the same reply. */
   const uint64_t shader_base = AGX_M5_SHADER_BASE;
   struct agx_m5_va_layout m5;
   CHECK(agx_m5_va_layout(vm_start, vm_end, vm_kernel_min, shader_base, &m5));
   struct agx_d3dkmt_vm_plan plan;
   CHECK(agx_d3dkmt_plan_m5_vm(&policy.layout, vm_start, vm_end,
                               vm_kernel_min, shader_base, m5.driver_start,
                               m5.driver_end, &plan) == AGX_D3DKMT_OK);
   /* All three windows Honeykrisp binds are reserved, none reported outside:
    * the zero and scratch pages at 4 GiB (64 KiB granular), data, USC. */
   CHECK(plan.count == 3 && plan.outside_count == 0);
   CHECK(plan.ranges[0].base == AGX_ZERO_PAGE_ADDRESS &&
         plan.ranges[0].size == UINT64_C(0x20000));
   CHECK(plan.ranges[1].base == AGX_M5_DATA_START &&
         plan.ranges[1].size == AGX_M5_DATA_END - AGX_M5_DATA_START);
   CHECK(plan.ranges[2].base == shader_base &&
         plan.ranges[2].size == AGX_M5_SHADER_SIZE);
   for (uint32_t i = 0; i < plan.count; ++i) {
      const uint64_t b = plan.ranges[i].base, e = b + plan.ranges[i].size;
      CHECK(!(b < UINT64_C(0x1800000000) && UINT64_C(0x1000400000) < e));
      CHECK(!(b < m5.driver_end && m5.driver_start < e));
      CHECK(b % AGX_D3DKMT_RESERVATION_GRANULARITY == 0 &&
            plan.ranges[i].size % AGX_D3DKMT_RESERVATION_GRANULARITY == 0);
   }
   /* Mesa's driver window is the same 32 GiB as on Linux and holds the
    * KMD's fixed driver range. */
   CHECK(m5.driver_start == UINT64_C(0x1000000000) &&
         m5.driver_end == UINT64_C(0x1800000000));

   /* 5. Queue creation: the context record names the USC window at 2^40. */
   policy.usc_base = shader_base;
   policy.usc_size = AGX_D3DKMT_USC_SIZE;
   struct agxw_context_private ctx = {
      .version = AGXW_CONTEXT_PRIVATE_VERSION,
      .struct_size = sizeof(ctx),
      .priority = AGXW_PRIORITY_MEDIUM,
      .flags = AGXW_CONTEXT_PRIVATE_FLAG_VA_INTERLOCK,
      .usc_exec_base = shader_base,
   };
   CHECK(agxw_context_private_validate_layout(&ctx, sizeof(ctx), shader_base,
                                              AGX_D3DKMT_USC_SIZE,
                                              &policy.layout) == 0);

   /* 6. Binds: the device-open zero page (64 KiB, READ) and scratch page
    * (16 KiB, READ|WRITE) at 4 GiB as agx_open_device() creates them, then a
    * shader BO in the USC window and a buffer in the data window, through the
    * production bind policy. */
   struct agx_d3dkmt_policy bind_policy;
   CHECK(agx_d3dkmt_bind_policy(shader_base, &policy, &bind_policy) ==
         AGX_D3DKMT_OK);
   {
      const struct agx_d3dkmt_bind open_binds[2] = {
         {.flags = AGX_D3DKMT_BIND_READ, .kmt_handle = 0x40000001u,
          .range = AGX_ZERO_PAGE_SIZE, .addr = AGX_ZERO_PAGE_ADDRESS},
         {.flags = AGX_D3DKMT_BIND_READ | AGX_D3DKMT_BIND_WRITE,
          .kmt_handle = 0x40000002u, .range = UINT64_C(0x4000),
          .addr = AGX_SCRATCH_PAGE_ADDRESS},
      };
      struct agx_kmt_updategpuva_op open_ops[4];
      uint32_t n = 0;
      CHECK(AGX_SCRATCH_PAGE_ADDRESS == UINT64_C(0x100010000));
      CHECK(agx_d3dkmt_translate_binds(open_binds, 2, &bind_policy, open_ops,
                                       4, &n) == AGX_D3DKMT_OK && n == 2);
      CHECK(agx_d3dkmt_validate_translated_binds(open_binds, 2, &bind_policy,
                                                 open_ops, n) ==
            AGX_D3DKMT_OK);
      for (uint32_t i = 0; i < n; ++i) {
         const uint64_t b = open_ops[i].MapProtect.BaseAddress;
         const uint64_t e = b + open_ops[i].MapProtect.SizeInBytes;
         CHECK(b >= plan.ranges[0].base &&
               e <= plan.ranges[0].base + plan.ranges[0].size);
      }
      /* A bind into the KMD's driver range is refused, at either end. */
      const struct agx_d3dkmt_bind driver_binds[2] = {
         {.flags = AGX_D3DKMT_BIND_READ, .kmt_handle = 0x40000003u,
          .range = UINT64_C(0x4000), .addr = UINT64_C(0x1000400000)},
         {.flags = AGX_D3DKMT_BIND_READ, .kmt_handle = 0x40000004u,
          .range = UINT64_C(0x4000), .addr = UINT64_C(0x17ffffc000)},
      };
      for (uint32_t i = 0; i < 2; ++i)
         CHECK(agx_d3dkmt_translate_binds(&driver_binds[i], 1, &bind_policy,
                                          open_ops, 4, &n) ==
               AGX_D3DKMT_ERR_INVAL);
   }
   const uint64_t shader_bo = shader_base + UINT64_C(0x10000);
   const uint64_t buffer_bo = AGX_M5_DATA_START + UINT64_C(0x200000);
   const struct agx_d3dkmt_bind binds[2] = {
      {.flags = AGX_D3DKMT_BIND_READ, .kmt_handle = 0x40000041u,
       .range = UINT64_C(0x10000), .addr = shader_bo},
      {.flags = AGX_D3DKMT_BIND_READ | AGX_D3DKMT_BIND_WRITE,
       .kmt_handle = 0x40000042u, .range = UINT64_C(0x10000),
       .addr = buffer_bo},
   };
   struct agx_kmt_updategpuva_op ops[8];
   uint32_t nops = 0;
   CHECK(agx_d3dkmt_translate_binds(binds, 2, &bind_policy, ops, 8, &nops) ==
         AGX_D3DKMT_OK);
   CHECK(nops >= 2);
   CHECK(agx_d3dkmt_validate_translated_binds(binds, 2, &bind_policy, ops,
                                              nops) == AGX_D3DKMT_OK);

   /* 7. A submit whose read set names the USC-window buffer: built and
    * validated exactly as d3dkmt_submit() does. */
   struct {
      struct agxw_submit_private_v3 header;
      struct agxw_submit_read_range ranges[4];
   } submit;
   memset(&submit, 0, sizeof(submit));
   uint32_t count = 0;
   CHECK(agx_d3dkmt_read_range_add_layout(&policy.layout, submit.ranges,
                                          &count, 4, AGX_ZERO_PAGE_ADDRESS,
                                          AGX_ZERO_PAGE_SIZE) == AGX_D3DKMT_OK);
   CHECK(agx_d3dkmt_read_range_add_layout(&policy.layout, submit.ranges,
                                          &count, 4,
                                          AGX_M5_DATA_START + UINT64_C(0x10000),
                                          UINT64_C(0x10000)) == AGX_D3DKMT_OK);
   CHECK(agx_d3dkmt_read_range_add_layout(&policy.layout, submit.ranges,
                                          &count, 4, buffer_bo,
                                          UINT64_C(0x10000)) == AGX_D3DKMT_OK);
   CHECK(agx_d3dkmt_read_range_add_layout(&policy.layout, submit.ranges,
                                          &count, 4, shader_bo,
                                          UINT64_C(0x10000)) == AGX_D3DKMT_OK);
   CHECK(count == 4);
   submit.header.base.version = AGXW_SUBMIT_PRIVATE_VERSION_V3;
   submit.header.base.struct_size = sizeof(submit.header);
   submit.header.base.flags = AGXW_SUBMIT_READ_SET_COMPLETE;
   submit.header.read_range_count = count;
   const uint32_t size =
      (uint32_t)(sizeof(submit.header) + count * sizeof(submit.ranges[0]));
   CHECK(agxw_submit_private_validate_layout(&submit.header.base, size,
                                             &policy.layout) == 0);
   /* The G14 window the validator used before refuses the same record. */
   CHECK(agxw_submit_private_validate(&submit.header.base, size) != 0);
   /* The driver range never appears in a valid read set. */
   CHECK(agx_d3dkmt_read_range_add_layout(&policy.layout, submit.ranges,
                                          &count, 4, UINT64_C(0x1000400000),
                                          UINT64_C(0x4000)) ==
         AGX_D3DKMT_ERR_INVAL);

   if (failures) {
      fprintf(stderr, "hk-j813-params: %d/%d checks FAILED\n", failures,
              checks);
      return 1;
   }
   printf("hk-j813-params: %d checks passed\n", checks);
   return 0;
}
