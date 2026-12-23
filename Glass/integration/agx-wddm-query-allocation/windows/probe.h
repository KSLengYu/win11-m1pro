/* SPDX-License-Identifier: MIT */
#ifndef AGXW_QUERY_PROBE_H
#define AGXW_QUERY_PROBE_H
#include <stdio.h>
#include "g17tc_kmt.h"
#include "agxw_contract.h"
#ifdef _WIN32
#define QP_API __stdcall
#else
#define QP_API
#endif
#define QP_BYTES UINT64_C(65537)
#define QP_ALLOCATED UINT64_C(131072)
#define QP_FLAGS (AGXW_ALLOC_WRITEBACK | AGXW_ALLOC_VM_PRIVATE)
#define QP_CASES 6
#define QP_INVALID_PARAMETER ((int32_t)0xc000000du)
#define QP_INVALID_HANDLE ((int32_t)0xc0000008u)
struct qp_api {
    kmt_status (QP_API *OpenAdapterFromLuid)(struct kmt_openadapterfromluid *);
    kmt_status (QP_API *CloseAdapter)(const struct kmt_closeadapter *);
    kmt_status (QP_API *QueryAdapterInfo)(const struct kmt_queryadapterinfo *);
    kmt_status (QP_API *CreateDevice)(struct kmt_createdevice *);
    kmt_status (QP_API *DestroyDevice)(const struct kmt_destroydevice *);
    kmt_status (QP_API *CreateAllocation2)(struct kmt_createallocation *);
    kmt_status (QP_API *DestroyAllocation2)(const struct kmt_destroyallocation2 *);
    kmt_status (QP_API *Escape)(const struct kmt_escape *);
    void (*progress)(const char *);
};
struct qp_call { int attempted; kmt_status status; };
struct qp_case {
    const char *name; int expected_success, passed;
    kmt_handle device;
    struct qp_call call;
    struct agxw_escape_header header;
    struct agxw_allocation_info info;
};
struct qp_result {
    int passed, identity_ok, ownership_uncertain, cleanup_complete;
    const char *failure;
    struct kmt_luid luid;
    struct agxw_adapter_identity identity;
    kmt_handle adapter, device_a, device_b, allocation;
    struct qp_call open_adapter, query_identity, create_a, create_b, create_allocation;
    struct qp_call destroy_allocation, destroy_b, destroy_a, close_adapter;
    unsigned case_count;
    struct qp_case cases[QP_CASES];
};
int qp_run(const struct qp_api *,struct kmt_luid,struct qp_result *);
void qp_json(FILE *,const struct qp_result *,const char *);
#endif
