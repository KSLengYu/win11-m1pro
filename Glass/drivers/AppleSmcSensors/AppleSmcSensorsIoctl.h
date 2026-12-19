/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_SENSORS_IOCTL_H
#define APPLE_SMC_SENSORS_IOCTL_H

#ifdef _KERNEL_MODE
#include <ntddk.h>
#include <stdint.h>
#else
#include <windows.h>
#include <stdint.h>
#endif

/* {7B8E4C1A-9F2D-4E53-A1C6-881550000001} */
DEFINE_GUID(GUID_DEVINTERFACE_APPLE_SMC_SENSORS,
    0x7b8e4c1a, 0x9f2d, 0x4e53, 0xa1, 0xc6, 0x88, 0x15, 0x50, 0x00, 0x00, 0x01);

#define FILE_DEVICE_APPLE_SMC_SENSORS 0x8155u

#define IOCTL_APPLE_SMC_SENSORS_GET_SNAPSHOT \
    CTL_CODE(FILE_DEVICE_APPLE_SMC_SENSORS, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)

#define APPLE_SMC_TEMP_SENSOR_COUNT 8u
#define APPLE_SMC_ELEC_SENSOR_COUNT 8u

typedef struct _APPLE_SMC_TEMP_READING {
    char     Key[4];
    char     Name[28];
    int32_t  MilliCelsius;
    uint32_t Valid;
} APPLE_SMC_TEMP_READING;

typedef struct _APPLE_SMC_ELEC_READING {
    char     Key[4];
    char     Name[28];
    int32_t  MilliUnits; /* mW, mV, mA, or level */
    uint32_t UnitKind;   /* 1=mW, 2=mV, 3=mA, 4=level */
    uint32_t Valid;
    uint32_t Reserved;
} APPLE_SMC_ELEC_READING;

typedef struct _APPLE_SMC_SENSORS_SNAPSHOT {
    uint32_t Version;
    uint32_t Size;
    uint32_t SmcLinkUp;
    uint32_t SmcSessionUp;
    uint32_t VhfStarted;
    uint32_t OpRegionRegistered;
    uint32_t PollCount;
    uint32_t LidOpen;          /* 1 = open (MSLD == 0), 0 = closed */
    uint32_t LidValid;
    uint32_t PowerButtonDown;  /* 1 = held (bHLD bit 0) */
    uint32_t ThermalPressure;  /* mTPL */
    uint32_t Reserved;
    int32_t  LastVhfStatus;
    int32_t  LastOpRegionStatus;
    int32_t  LastSmcStatus;
    uint32_t TempCount;
    uint32_t ElecCount;
    uint32_t FeatureGets;
    uint32_t FeatureSets;
    uint32_t InputSubmits;
    APPLE_SMC_TEMP_READING Temps[APPLE_SMC_TEMP_SENSOR_COUNT];
    APPLE_SMC_ELEC_READING Elecs[APPLE_SMC_ELEC_SENSOR_COUNT];
} APPLE_SMC_SENSORS_SNAPSHOT;

#define APPLE_SMC_SENSORS_SNAPSHOT_VERSION 1u

#endif /* APPLE_SMC_SENSORS_IOCTL_H */
