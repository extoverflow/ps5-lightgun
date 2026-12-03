/*
 * ps5-lightgun - minimal HID report descriptor parser and input report decoder.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Enough of the HID 1.11 item grammar (sections 6.2.2.4-6.2.2.8) to find the
 * fields a light gun uses: absolute X/Y, buttons and keyboard usages, with the
 * application collection each belongs to. Pure C, no platform calls, so it is
 * unit-tested on the build host (tests/test_hidparse.c).
 */
#ifndef HIDPARSE_H
#define HIDPARSE_H

#include <stddef.h>
#include <stdint.h>

#define HID_MAX_FIELDS 96

/* Application collection usages (Generic Desktop page). */
#define HID_APP_MOUSE 0x02
#define HID_APP_JOYSTICK 0x04
#define HID_APP_GAMEPAD 0x05
#define HID_APP_KEYBOARD 0x06

typedef struct HidField {
    uint8_t report_id;   /* 0 when the descriptor has no report IDs */
    uint8_t bit_size;
    uint8_t count;       /* > 1 only for arrays */
    uint8_t flags;       /* main item data: bit0 constant, bit1 variable, bit2 relative */
    uint16_t bit_off;    /* from the start of the report data (after the ID byte) */
    uint16_t usage_page;
    uint16_t usage;      /* variable fields: the usage of this element */
    uint16_t usage_min;  /* arrays: usage of value logical_min */
    uint16_t usage_max;
    uint16_t app;        /* application collection usage (Generic Desktop), 0 none */
    int32_t lmin, lmax;
} HidField;

typedef struct HidDesc {
    HidField field[HID_MAX_FIELDS];
    int nfields;
    int has_ids;
    int truncated;              /* more fields than HID_MAX_FIELDS */
    uint16_t in_bits[256];      /* input report length in bits, per report ID */
    uint16_t out_bits[256];     /* output report length in bits, per report ID */
    uint16_t feat_bits[256];    /* feature report length in bits, per report ID */
} HidDesc;

/* What one input report said. *_seen tells which parts it carried. */
typedef struct HidInput {
    int xy_seen;
    int abs;            /* X/Y were absolute */
    uint16_t app;       /* application collection of X/Y */
    int32_t x, y;
    int32_t x_min, x_max, y_min, y_max;
    int buttons_seen;
    uint32_t buttons;   /* Button page: bit n-1 = button n */
    uint16_t buttons_app;
    int keys_seen;
    uint8_t keys[8];    /* Keyboard page usages pressed (arrays and variable bits) */
    int nkeys;
} HidInput;

/* Returns 0, or -1 for a malformed descriptor (partial result kept). */
int hid_parse(const uint8_t *desc, size_t len, HidDesc *out);

/* Decodes one input report as read from the interrupt endpoint. Returns 0, or
 * -1 when the report ID is unknown. */
int hid_decode(const HidDesc *d, const uint8_t *report, size_t len, HidInput *in);

/* Human-readable one-line summary of field i (for the probe log). */
void hid_field_str(const HidField *f, char *buf, size_t size);

#endif
