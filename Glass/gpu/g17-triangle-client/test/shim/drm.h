/* SPDX-License-Identifier: MIT */
/* Minimal stand-in for <drm/drm.h> so the Linux asahi_drm.h uapi header can be
 * compiled on the macOS host for a layout/encoding comparison. Only the types
 * and ioctl macros asahi_drm.h names; nothing here is ever executed. */
#ifndef G17TC_SHIM_DRM_H
#define G17TC_SHIM_DRM_H
#include <stdint.h>
typedef uint8_t __u8;
typedef uint16_t __u16;
typedef uint32_t __u32;
typedef uint64_t __u64;
typedef int8_t __s8;
typedef int16_t __s16;
typedef int32_t __s32;
typedef int64_t __s64;
#define DRM_COMMAND_BASE 0x40
#define DRM_IO(nr) (nr)
#define DRM_IOR(nr, type) (nr)
#define DRM_IOW(nr, type) (nr)
#define DRM_IOWR(nr, type) (nr)
#endif
