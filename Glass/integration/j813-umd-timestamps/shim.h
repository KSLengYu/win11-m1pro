/* SPDX-License-Identifier: MIT */
/* Model boundary for the GET_TIME case (run.py). The real Mesa bodies of d3dkmt_escape, d3dkmt_get_time,
 * agx_get_gpu_timestamp, agx_init_timestamps, agx_gpu_timestamp_to_ns, hk_get_timestamp and Gallium's
 * agx_get_timestamp are injected after this file; the escape ABI (struct agxw_escape_header, AGXW_ESC_GET_TIME,
 * AGXW_GET_TIME_SIZE) comes from the matching AuroraSilicon contract. Only D3DKMTEscape is modeled (e2e.c). */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "agxw_contract.h"

#define NSEC_PER_SEC UINT64_C(1000000000)
typedef int32_t agx_kmt_status;
#define AGX_KMT_SUCCESS(s) ((agx_kmt_status)(s) >= 0)
typedef uint32_t agx_kmt_handle;
struct agx_kmt_escape {
    agx_kmt_handle hAdapter;
    void *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
};
struct agx_d3dkmt_winsys {
    agx_kmt_handle adapter;
    struct { agx_kmt_status (*Escape)(struct agx_kmt_escape *); } fns;
};
/* include/drm-uapi/asahi_drm.h:1874-1880: "@gpu_timestamp: On return, the GPU timestamp in nanoseconds." */
struct drm_asahi_get_time {
    uint64_t flags;
    uint64_t gpu_timestamp;
};
_Static_assert(sizeof(struct drm_asahi_get_time) == AGXW_GET_TIME_SIZE, "GET_TIME escape payload size");
#define DRM_IOCTL_ASAHI_GET_TIME 0x4d
struct agx_device;
struct agx_device_ops { int (*simple_ioctl)(struct agx_device *, unsigned, void *); };
struct agx_device {
    struct agx_device_ops ops;
    struct agx_d3dkmt_winsys *ws;
    struct { uint64_t command_timestamp_frequency_hz; } params;
    struct { uint64_t num, den; } user_timestamp_to_ns;
};
static struct agx_d3dkmt_winsys *agx_d3dkmt_ws(struct agx_device *d) { return d->ws; }
static int agx_d3dkmt_fail(agx_kmt_status st) { (void)st; errno = EIO; return -1; }
static uint64_t gcd(uint64_t a, uint64_t b) { while (b) { uint64_t t = a % b; a = b; b = t; } return a; }
typedef int VkResult;
#define VK_SUCCESS 0
struct vk_device { int unused; };
struct hk_device { struct vk_device vk; struct agx_device dev; };
#define container_of(ptr, type, member) ((type *)((char *)(ptr) - offsetof(type, member)))
struct pipe_screen { struct agx_device *dev; };
static struct agx_device *agx_device(struct pipe_screen *s) { return s->dev; }
static int d3dkmt_get_time(struct agx_device *dev, struct drm_asahi_get_time *t);
