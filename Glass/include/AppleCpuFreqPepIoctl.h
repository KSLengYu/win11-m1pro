/* SPDX-License-Identifier: MIT */
/*
 * Public IOCTL interface for \\.\AuroraCpuFreq (unified AppleCpuFreqPep.sys).
 */
#pragma once

#define APPLE_CPUFREQ_DEVICE_TYPE          0x8a31u
#define IOCTL_APPLE_CPUFREQ_PEP_STATUS \
    CTL_CODE(APPLE_CPUFREQ_DEVICE_TYPE, 0x800u, METHOD_BUFFERED, FILE_READ_ACCESS)

#define APPLE_CPUFREQ_PEP_STATUS_VERSION   3u
#define APPLE_CPUFREQ_MAX_DOMAINS          8u

typedef struct _APPLE_CPUFREQ_DOMAIN_STATUS {
    ULONG MinimumState;
    ULONG MaximumState;
    ULONG ThermalMaxState;
    ULONG Members;
    ULONG CurrentState;      /* Hardware-granted CUR_PS or CLUSTER_PSTATE */
    ULONG DesiredState;      /* Last commanded P-state in CLUSTER_PSTATE +0x20 */
    ULONG CurrentMhz;
    ULONG MaxMhz;
    ULONG LastStatus;
    ULONGLONG Requests;
    ULONGLONG Failures;
} APPLE_CPUFREQ_DOMAIN_STATUS;

typedef struct _APPLE_CPUFREQ_PEP_STATUS {
    ULONG Version;               /* APPLE_CPUFREQ_PEP_STATUS_VERSION (3) */
    ULONG ChipId;                /* e.g. 0x6031 (M3 Max), 0x8142 (M5) */
    ULONG Domains;               /* Active cluster count (<= APPLE_CPUFREQ_MAX_DOMAINS) */
    ULONG RegisteredProcessors;  /* Logical processors registered with PoFx */
    ULONG RegistrationStatus;
    ULONG ThermalLevel;          /* 0=Normal, 1=Warm, 2=Hot, 3=Critical */
    LONG DieDeciC;               /* e.g. 562 = 56.2 C */
    LONG SkinDeciC;              /* 0 when chassis does not use skin sensors */
    ULONG SmcPolls;
    ULONG SmcConnected;
    ULONG ThermalThrottleEvents;
    ULONG IdleStatesAdvertised;  /* 1 (C1 WFI) or 2 (C1 WFI + C2 Deep WFI) */
    ULONGLONG IdleExecutes;      /* Total PEP_NOTIFY_PPM_IDLE_EXECUTE calls */
    ULONGLONG DeepIdleExecutes;  /* Total C2 Deep WFI executions */
    ULONGLONG Notifications[64];
    APPLE_CPUFREQ_DOMAIN_STATUS Domain[APPLE_CPUFREQ_MAX_DOMAINS];
} APPLE_CPUFREQ_PEP_STATUS;
