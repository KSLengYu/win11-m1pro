/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>

/* Registry state is separately owned; no delayed pointer into pDrvPrivate. */
typedef struct TritonDdiScope {
    void *control;
    bool construction;
    bool committed;
    bool progress;
    void (*abort_create)(const void *);
} TritonDdiScope;

bool tritonDdiCreate(const void *owner, TritonDdiScope *scope,
                     void (*abort_create)(const void *),
                     void (*process_runtime)(const void *));
bool tritonDdiEnter(const void *owner, TritonDdiScope *scope);
void tritonDdiLeave(TritonDdiScope *scope);
void *tritonDdiCloseBegin(const void *owner);
void tritonDdiCloseEnd(void *control);
void tritonDdiDispose(void **control);

/* First-draw call map: every DDI scope below counts its call site. The first
 * call registers the site (and logs it in the first-draw process only,
 * tritonFirstDraw.c); every later call is one interlocked increment. */
struct triton_fd_site {
    const char *name;
    long volatile count;
};
void tritonFdSiteFirst(struct triton_fd_site *site);
#define TRITON_FD_SITE(tag_) \
    static struct triton_fd_site _fd_site_##tag_ = {__func__, 0}; \
    if (InterlockedIncrement(&_fd_site_##tag_.count) == 1) \
        tritonFdSiteFirst(&_fd_site_##tag_)

/* All current Triton builds use the pinned Clang toolchain. Cleanup covers
 * every ordinary return, including the numerous error paths in DDI bodies. */
#if !defined(__clang__) && !defined(__GNUC__)
#error Triton DDI scopes require compiler cleanup attribute support
#endif
#define TRITON_DDI_GUARD(owner_, failure_) \
    TRITON_FD_SITE(g); \
    TritonDdiScope _triton_ddi_scope __attribute__((cleanup(tritonDdiLeave))) = {0}; \
    if (!tritonDdiEnter((owner_), &_triton_ddi_scope)) { failure_; }
#define TRITON_DDI_CREATE_SCOPE(owner_, abort_, process_, failure_) \
    TRITON_FD_SITE(c); \
    TritonDdiScope _triton_ddi_scope __attribute__((cleanup(tritonDdiLeave))) = {0}; \
    if (!tritonDdiCreate((owner_), &_triton_ddi_scope, (abort_), (process_))) { failure_; }
#define TRITON_DDI_CREATE_COMMIT() (_triton_ddi_scope.committed = true)

#define TRITON_DDI_PROGRESS() (_triton_ddi_scope.progress = true)
#define TRITON_DDI_DESTROY_SCOPE(owner_, failure_) \
    TRITON_FD_SITE(d); \
    void *_triton_close_scope __attribute__((cleanup(tritonDdiDispose))) = tritonDdiCloseBegin(owner_); \
    if (!_triton_close_scope) { failure_; }
