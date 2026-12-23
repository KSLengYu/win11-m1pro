/* SPDX-License-Identifier: MIT */
#include "AppleSmcSensorsHid.h"

typedef struct _DESC_WRITER {
    uint8_t *Buf;
    size_t   Cap;
    size_t   Len;
    int      Overflow;
} DESC_WRITER;

static void DwEmit(DESC_WRITER *w, const uint8_t *bytes, size_t n)
{
    size_t i;
    if (w->Overflow || w->Len + n > w->Cap) {
        w->Overflow = 1;
        return;
    }
    for (i = 0; i < n; i++)
        w->Buf[w->Len++] = bytes[i];
}

static void DwEmitByte(DESC_WRITER *w, uint8_t b)
{
    DwEmit(w, &b, 1);
}

static void DwEmitCommonFeatureSelectors(DESC_WRITER *w)
{
    static const uint8_t selectors[] = {
        /* Connection Type (0x0309) : 1..3 */
        0x0A, 0x09, 0x03,
        0x15, 0x01,
        0x25, 0x03,
        0x75, 0x08,
        0x95, 0x01,
        0xA1, 0x02,
            0x0A, 0x30, 0x08, /* PC Integrated */
            0x0A, 0x31, 0x08, /* PC Attached */
            0x0A, 0x32, 0x08, /* PC External */
            0xB1, 0x00,       /* Feature (Data,Arr,Abs) */
        0xC0,

        /* Reporting State (0x0316) : 1..6 */
        0x0A, 0x16, 0x03,
        0x15, 0x01,
        0x25, 0x06,
        0x75, 0x08,
        0x95, 0x01,
        0xA1, 0x02,
            0x0A, 0x40, 0x08, /* No Events */
            0x0A, 0x41, 0x08, /* All Events */
            0x0A, 0x42, 0x08, /* Threshold Events */
            0x0A, 0x43, 0x08, /* Wake On No Events */
            0x0A, 0x44, 0x08, /* Wake On All Events */
            0x0A, 0x45, 0x08, /* Wake On Threshold Events */
            0xB1, 0x00,
        0xC0,

        /* Power State (0x0319) : 1..6 */
        0x0A, 0x19, 0x03,
        0x15, 0x01,
        0x25, 0x06,
        0x75, 0x08,
        0x95, 0x01,
        0xA1, 0x02,
            0x0A, 0x50, 0x08, /* Undefined */
            0x0A, 0x51, 0x08, /* D0 Full Power */
            0x0A, 0x52, 0x08, /* D1 Low Power */
            0x0A, 0x53, 0x08, /* D2 Standby */
            0x0A, 0x54, 0x08, /* D3 Sleep */
            0x0A, 0x55, 0x08, /* D4 Off */
            0xB1, 0x00,
        0xC0,

        /* Sensor Status / State (0x0303) : 1..7 */
        0x0A, 0x03, 0x03,
        0x15, 0x01,
        0x25, 0x07,
        0x75, 0x08,
        0x95, 0x01,
        0xA1, 0x02,
            0x0A, 0x00, 0x08, /* Undefined */
            0x0A, 0x01, 0x08, /* Ready */
            0x0A, 0x02, 0x08, /* Not Available */
            0x0A, 0x03, 0x08, /* No Data */
            0x0A, 0x04, 0x08, /* Initializing */
            0x0A, 0x05, 0x08, /* Access Denied */
            0x0A, 0x06, 0x08, /* Error */
            0xB1, 0x00,
        0xC0,

        /* Report Interval (0x030E), uint32 ms */
        0x0A, 0x0E, 0x03,
        0x15, 0x00,
        0x27, 0xFF, 0xFF, 0xFF, 0x7F,
        0x75, 0x20,
        0x95, 0x01,
        0x55, 0x00,
        0xB1, 0x02,

        /* Minimum Report Interval (0x0304), uint32 ms */
        0x0A, 0x04, 0x03,
        0x15, 0x00,
        0x27, 0xFF, 0xFF, 0xFF, 0x7F,
        0x75, 0x20,
        0x95, 0x01,
        0x55, 0x00,
        0xB1, 0x02
    };
    DwEmit(w, selectors, sizeof(selectors));
}

static void DwEmitStringFeatures(DESC_WRITER *w)
{
    static const uint8_t strings[] = {
        /* Friendly Name (0x0301): 24 UTF-16LE chars */
        0x0A, 0x01, 0x03,
        0x15, 0x00,
        0x27, 0xFF, 0xFF, 0x00, 0x00,
        0x75, 0x10,
        0x95, SMC_HID_STR_CHARS,
        0x55, 0x00,
        0xB1, 0x02,

        /* Manufacturer (0x0305): 24 UTF-16LE chars */
        0x0A, 0x05, 0x03,
        0x15, 0x00,
        0x27, 0xFF, 0xFF, 0x00, 0x00,
        0x75, 0x10,
        0x95, SMC_HID_STR_CHARS,
        0x55, 0x00,
        0xB1, 0x02,

        /* Model (0x0306): 24 UTF-16LE chars */
        0x0A, 0x06, 0x03,
        0x15, 0x00,
        0x27, 0xFF, 0xFF, 0x00, 0x00,
        0x75, 0x10,
        0x95, SMC_HID_STR_CHARS,
        0x55, 0x00,
        0xB1, 0x02
    };
    DwEmit(w, strings, sizeof(strings));
}

static void DwEmitCommonInputSelectors(DESC_WRITER *w)
{
    static const uint8_t selectors[] = {
        /* Sensor State (0x0201) : 1..7 */
        0x0A, 0x01, 0x02,
        0x15, 0x01,
        0x25, 0x07,
        0x75, 0x08,
        0x95, 0x01,
        0xA1, 0x02,
            0x0A, 0x00, 0x08,
            0x0A, 0x01, 0x08,
            0x0A, 0x02, 0x08,
            0x0A, 0x03, 0x08,
            0x0A, 0x04, 0x08,
            0x0A, 0x05, 0x08,
            0x0A, 0x06, 0x08,
            0x81, 0x00,       /* Input (Data,Arr,Abs) */
        0xC0,

        /* Sensor Event (0x0202) : 1..6 */
        0x0A, 0x02, 0x02,
        0x15, 0x01,
        0x25, 0x06,
        0x75, 0x08,
        0x95, 0x01,
        0xA1, 0x02,
            0x0A, 0x10, 0x08, /* Unknown */
            0x0A, 0x11, 0x08, /* State Changed */
            0x0A, 0x12, 0x08, /* Property Changed */
            0x0A, 0x13, 0x08, /* Data Updated */
            0x0A, 0x14, 0x08, /* Poll Response */
            0x0A, 0x15, 0x08, /* Change Sensitivity */
            0x81, 0x00,
        0xC0
    };
    DwEmit(w, selectors, sizeof(selectors));
}

static void DwEmitTempSensor(DESC_WRITER *w, uint8_t reportId)
{
    static const uint8_t header[] = {
        0x05, 0x20,       /* USAGE_PAGE (Sensor) */
        0x0A, 0x33, 0x00, /* USAGE (Environmental: Temperature 0x0033) */
        0xA1, 0x00        /* COLLECTION (Physical) */
    };
    static const uint8_t tempFeatureProps[] = {
        /* Change Sensitivity Abs (0x0434 | 0x1000 = 0x1434), uint16, 0.01 C */
        0x0A, 0x34, 0x14,
        0x15, 0x00,
        0x26, 0xFF, 0x7F,
        0x75, 0x10,
        0x95, 0x01,
        0x55, 0x0E,       /* UNIT_EXPONENT (-2) */
        0xB1, 0x02,

        /* Maximum (0x0434 | 0x2000 = 0x2434), int16, 0.01 C */
        0x0A, 0x34, 0x24,
        0x16, 0x01, 0x80, /* LOGICAL_MINIMUM (-32767) */
        0x26, 0xFF, 0x7F, /* LOGICAL_MAXIMUM (32767) */
        0x75, 0x10,
        0x95, 0x01,
        0x55, 0x0E,
        0xB1, 0x02,

        /* Minimum (0x0434 | 0x3000 = 0x3434), int16, 0.01 C */
        0x0A, 0x34, 0x34,
        0x16, 0x01, 0x80,
        0x26, 0xFF, 0x7F,
        0x75, 0x10,
        0x95, 0x01,
        0x55, 0x0E,
        0xB1, 0x02
    };
    static const uint8_t tempDataField[] = {
        /* Data Field: Temperature (0x0434), int16, 0.01 C (Celsius) */
        0x0A, 0x34, 0x04,
        0x16, 0x01, 0x80,
        0x26, 0xFF, 0x7F,
        0x75, 0x10,
        0x95, 0x01,
        0x55, 0x0E,       /* UNIT_EXPONENT (-2) */
        0x81, 0x02        /* INPUT (Data,Var,Abs) */
    };

    DwEmit(w, header, sizeof(header));

    /* Report ID (Feature + Input share the same Report ID per HID Sensor spec) */
    DwEmitByte(w, 0x85);
    DwEmitByte(w, reportId);

    DwEmitCommonFeatureSelectors(w);
    DwEmit(w, tempFeatureProps, sizeof(tempFeatureProps));
    DwEmitStringFeatures(w);

    DwEmitCommonInputSelectors(w);
    DwEmit(w, tempDataField, sizeof(tempDataField));

    DwEmitByte(w, 0xC0); /* END_COLLECTION (Physical) */
}

static void DwEmitCustomSensor(DESC_WRITER *w, uint8_t reportId)
{
    static const uint8_t header[] = {
        0x05, 0x20,       /* USAGE_PAGE (Sensor) */
        0x0A, 0xE1, 0x00, /* USAGE (Other: Custom 0x00E1) */
        0xA1, 0x00        /* COLLECTION (Physical) */
    };
    static const uint8_t customDataFields[] = {
        /* Custom Value 1..8 (0x0544..0x054B), int32 */
        0x0A, 0x44, 0x05,
        0x0A, 0x45, 0x05,
        0x0A, 0x46, 0x05,
        0x0A, 0x47, 0x05,
        0x0A, 0x48, 0x05,
        0x0A, 0x49, 0x05,
        0x0A, 0x4A, 0x05,
        0x0A, 0x4B, 0x05,
        0x17, 0x01, 0x00, 0x00, 0x80, /* LOGICAL_MINIMUM (-2147483647) */
        0x27, 0xFF, 0xFF, 0xFF, 0x7F, /* LOGICAL_MAXIMUM (2147483647) */
        0x75, 0x20,                   /* REPORT_SIZE (32) */
        0x95, 0x08,                   /* REPORT_COUNT (8) */
        0x55, 0x00,                   /* UNIT_EXPONENT (0) */
        0x81, 0x02                    /* INPUT (Data,Var,Abs) */
    };

    DwEmit(w, header, sizeof(header));
    DwEmitByte(w, 0x85);
    DwEmitByte(w, reportId);

    DwEmitCommonFeatureSelectors(w);
    DwEmitStringFeatures(w);

    DwEmitCommonInputSelectors(w);
    DwEmit(w, customDataFields, sizeof(customDataFields));

    DwEmitByte(w, 0xC0); /* END_COLLECTION (Physical) */
}

size_t AppleSmcSensorsBuildHidDescriptor(uint8_t *OutBuf, size_t Capacity)
{
    DESC_WRITER w;
    uint8_t i;
    static const uint8_t appHeader[] = {
        0x05, 0x20,       /* USAGE_PAGE (Sensor) */
        0x0A, 0x01, 0x00, /* USAGE (Sensor Collection 0x0001) */
        0xA1, 0x01        /* COLLECTION (Application) */
    };

    if (OutBuf == NULL || Capacity == 0)
        return 0;

    w.Buf = OutBuf;
    w.Cap = Capacity;
    w.Len = 0;
    w.Overflow = 0;

    DwEmit(&w, appHeader, sizeof(appHeader));

    for (i = 0; i < SMC_HID_TEMP_COUNT; i++) {
        DwEmitTempSensor(&w, (uint8_t)(SMC_HID_TEMP_REPORT_ID_BASE + i));
    }
    DwEmitCustomSensor(&w, SMC_HID_CUSTOM_REPORT_ID);

    DwEmitByte(&w, 0xC0); /* END_COLLECTION (Application) */

    return w.Overflow ? 0 : w.Len;
}

void AppleSmcSensorsFillUtf16(uint16_t *Dst, size_t DstChars, const char *Ascii)
{
    size_t i = 0;
    if (Dst == NULL || DstChars == 0)
        return;
    if (Ascii != NULL) {
        while (i + 1 < DstChars && Ascii[i] != '\0') {
            Dst[i] = (uint16_t)(uint8_t)Ascii[i];
            i++;
        }
    }
    while (i < DstChars) {
        Dst[i++] = 0;
    }
}
