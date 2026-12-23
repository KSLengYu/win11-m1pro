/* SPDX-License-Identifier: MIT */
#ifndef APPLE_AOP_SENSORS_IOCTL_H_
#define APPLE_AOP_SENSORS_IOCTL_H_

#include <stdint.h>

/* {A8156F20-7C4E-4B19-9D21-6E8F4A12C301} */
DEFINE_GUID(
    GUID_DEVINTERFACE_APPLE_AOP_SENSORS,
    0xa8156f20, 0x7c4e, 0x4b19,
    0x9d, 0x21, 0x6e, 0x8f, 0x4a, 0x12, 0xc3, 0x01);

#define FILE_DEVICE_APPLE_AOP_SENSORS 0x8156

#define IOCTL_APPLE_AOP_SENSORS_GET_STATE \
    ((ULONG)CTL_CODE(FILE_DEVICE_APPLE_AOP_SENSORS, 0x800, METHOD_BUFFERED, FILE_READ_DATA))

#define AOP_SVC_BIT_LAS         (1u << 0)
#define AOP_SVC_BIT_ACCEL       (1u << 1)
#define AOP_SVC_BIT_GYRO        (1u << 2)
#define AOP_SVC_BIT_DEVMOTION6  (1u << 3)
#define AOP_SVC_BIT_ALS         (1u << 4)
#define AOP_SVC_BIT_ALS_TEMP    (1u << 5)

typedef struct _APPLE_AOP_SENSORS_STATE {
    uint32_t StructSize;
    uint32_t BootStage;        /* 0=init, 1=rtkit, 2=setup, 3=afk, 4=running */
    uint32_t LastError;
    uint32_t DartError0;
    uint32_t DartExc0;
    uint32_t ServicesFound;    /* AOP_SVC_BIT_* */
    uint32_t ServicesValid;    /* AOP_SVC_BIT_* with >= 1 live sample */
    uint32_t TotalServices;    /* Total EPIC services announced */
    uint32_t AdtCalLoaded;     /* bit0=accel, bit1=gyro, bit2=als_file */
    uint32_t AlsModelId;       /* 0=unknown, 1=Redbird, 2=CT817, 3=FireFish2 */
    char     AlsModel[16];

    /* Live decoded values */
    uint32_t HingeAngleCentiDeg; /* 0..36000 (0.01 deg) */
    int32_t  AccelX_1e4G;        /* 0.0001 G */
    int32_t  AccelY_1e4G;
    int32_t  AccelZ_1e4G;
    int32_t  GyroX_1e2Dps;       /* 0.01 deg/s */
    int32_t  GyroY_1e2Dps;
    int32_t  GyroZ_1e2Dps;
    int16_t  QuatX_1e4;          /* 0.0001 */
    int16_t  QuatY_1e4;
    int16_t  QuatZ_1e4;
    int16_t  QuatW_1e4;
    uint32_t AlsLux_1e2;         /* 0.01 lux */
    uint32_t AlsCct_1e2K;        /* 0.01 Kelvin */
    int32_t  AlsTemp_1e2C;       /* 0.01 deg C */

    /* Sample counters */
    uint32_t LasSamples;
    uint32_t AccelSamples;
    uint32_t GyroSamples;
    uint32_t DevMotionSamples;
    uint32_t AlsSamples;
    uint32_t AlsTempSamples;
} APPLE_AOP_SENSORS_STATE;

#endif /* APPLE_AOP_SENSORS_IOCTL_H_ */
