/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_SENSORS_HID_H
#define APPLE_SMC_SENSORS_HID_H

#include <stdint.h>
#include <stddef.h>

/*
 * HID Sensor Collection V2 report layout for AppleSmcSensors.
 *
 * Top-level Application Collection:
 *   USAGE_PAGE (Sensor 0x20), USAGE (Sensor 0x0001)
 *   -> Matched natively by Windows inbox SensorsHidClassDriver (SensorsHid.dll)
 *      under Device Manager -> Sensors!
 *
 * Inside the Application Collection, 9 Physical Collections:
 *   Report ID 1..8 : Environmental Temperature (0x0033)
 *                    Data field: Temperature (0x0434), int16, Unit Exponent -2 (0.01 C)
 *   Report ID 9    : Custom Sensor (0x00E1)
 *                    Data fields: Custom Value 1..8 (0x0544..0x054B), int32
 *                    (PSTR mW, PDTR mW, PP0b mW, PP1b mW, VD0R mV, SBAV mV, ID0R mA, mTPL)
 *
 * All HID Named Array selector fields use 1-based logical min/max (1..N)
 * per Microsoft HID Sensors Usages specification.
 */

#define SMC_HID_TEMP_REPORT_ID_BASE  1u
#define SMC_HID_TEMP_COUNT           8u
#define SMC_HID_CUSTOM_REPORT_ID     9u
#define SMC_HID_REPORT_ID_MAX        9u

/* 1-based HID Sensor selector values (Microsoft HID Sensors Usages v1.12) */
#define HID_SENSOR_CONN_INTEGRATED   1u
#define HID_SENSOR_CONN_ATTACHED     2u
#define HID_SENSOR_CONN_EXTERNAL     3u

#define HID_SENSOR_REP_NO_EVENTS     1u
#define HID_SENSOR_REP_ALL_EVENTS    2u
#define HID_SENSOR_REP_THRESH_EVENTS 3u
#define HID_SENSOR_REP_WAKE_NONE     4u
#define HID_SENSOR_REP_WAKE_ALL      5u
#define HID_SENSOR_REP_WAKE_THRESH   6u

#define HID_SENSOR_PWR_UNDEFINED     1u
#define HID_SENSOR_PWR_D0_FULL       2u
#define HID_SENSOR_PWR_D1_LOW        3u
#define HID_SENSOR_PWR_D2_STANDBY    4u
#define HID_SENSOR_PWR_D3_SLEEP      5u
#define HID_SENSOR_PWR_D4_OFF        6u

#define HID_SENSOR_STATE_UNDEFINED   1u
#define HID_SENSOR_STATE_READY       2u
#define HID_SENSOR_STATE_NOT_AVAIL   3u
#define HID_SENSOR_STATE_NO_DATA     4u
#define HID_SENSOR_STATE_INIT        5u
#define HID_SENSOR_STATE_DENIED      6u
#define HID_SENSOR_STATE_ERROR       7u

#define HID_SENSOR_EVENT_UNKNOWN     1u
#define HID_SENSOR_EVENT_STATE_CHG   2u
#define HID_SENSOR_EVENT_PROP_CHG    3u
#define HID_SENSOR_EVENT_DATA_UPD    4u
#define HID_SENSOR_EVENT_POLL_RESP   5u
#define HID_SENSOR_EVENT_SENSITIVITY 6u

#define SMC_HID_STR_CHARS            24u /* UTF-16LE chars including NUL */
#define SMC_HID_STR_BYTES            (SMC_HID_STR_CHARS * 2u)

#pragma pack(push, 1)

/* Feature report for each Temperature Sensor (Report ID 1..8) */
typedef struct _SMC_HID_TEMP_FEATURE {
    uint8_t  ReportId;
    uint8_t  ConnectionType;         /* 1..3 */
    uint8_t  ReportingState;         /* 1..6 */
    uint8_t  PowerState;             /* 1..6 */
    uint8_t  SensorStatus;           /* 1..7 */
    uint32_t ReportIntervalMs;       /* ms */
    uint32_t MinReportIntervalMs;    /* ms */
    uint16_t ChangeSensitivityCenti; /* 0.01 C */
    int16_t  MaximumCenti;           /* 150.00 C = 15000 */
    int16_t  MinimumCenti;           /* -40.00 C = -4000 */
    uint16_t FriendlyName[SMC_HID_STR_CHARS];
    uint16_t Manufacturer[SMC_HID_STR_CHARS];
    uint16_t Model[SMC_HID_STR_CHARS];
} SMC_HID_TEMP_FEATURE;

/* Input report for each Temperature Sensor (Report ID 1..8) */
typedef struct _SMC_HID_TEMP_INPUT {
    uint8_t  ReportId;
    uint8_t  SensorState;            /* 1..7 */
    uint8_t  SensorEvent;            /* 1..6 */
    int16_t  TemperatureCenti;       /* 0.01 C */
} SMC_HID_TEMP_INPUT;

/* Feature report for Custom SMC Power/Electrical Sensor (Report ID 9) */
typedef struct _SMC_HID_CUSTOM_FEATURE {
    uint8_t  ReportId;
    uint8_t  ConnectionType;         /* 1..3 */
    uint8_t  ReportingState;         /* 1..6 */
    uint8_t  PowerState;             /* 1..6 */
    uint8_t  SensorStatus;           /* 1..7 */
    uint32_t ReportIntervalMs;       /* ms */
    uint32_t MinReportIntervalMs;    /* ms */
    uint16_t FriendlyName[SMC_HID_STR_CHARS];
    uint16_t Manufacturer[SMC_HID_STR_CHARS];
    uint16_t Model[SMC_HID_STR_CHARS];
} SMC_HID_CUSTOM_FEATURE;

/* Input report for Custom SMC Power/Electrical Sensor (Report ID 9) */
typedef struct _SMC_HID_CUSTOM_INPUT {
    uint8_t  ReportId;
    uint8_t  SensorState;            /* 1..7 */
    uint8_t  SensorEvent;            /* 1..6 */
    int32_t  Values[8];              /* Custom Values 1..8 */
} SMC_HID_CUSTOM_INPUT;

#pragma pack(pop)

/*
 * Builds the complete HID Sensor Collection V2 report descriptor into `OutBuf`.
 * Returns bytes written, or 0 if Capacity is insufficient.
 */
size_t AppleSmcSensorsBuildHidDescriptor(uint8_t *OutBuf, size_t Capacity);

/* Helper to copy an ASCII string into a fixed-length UTF-16LE buffer. */
void AppleSmcSensorsFillUtf16(uint16_t *Dst, size_t DstChars, const char *Ascii);

#endif /* APPLE_SMC_SENSORS_HID_H */
