/*
 * ps5-lightgun - minimal HID report descriptor parser and input report decoder.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "hidparse.h"

#include <stdio.h>
#include <string.h>

#define MAX_USAGES 64
#define MAX_DEPTH 16

typedef struct {
    uint16_t usage_page;
    int32_t lmin, lmax;
    uint8_t report_size;
    uint8_t report_id;
    uint16_t report_count;
} Globals;

static int32_t sign_extend(uint32_t v, int size)
{
    if (size == 1)
        return (int8_t)v;
    if (size == 2)
        return (int16_t)v;
    return (int32_t)v;
}

static void add_field(HidDesc *d, const HidField *f)
{
    if (d->nfields >= HID_MAX_FIELDS) {
        d->truncated = 1;
        return;
    }
    d->field[d->nfields++] = *f;
}

int hid_parse(const uint8_t *desc, size_t len, HidDesc *d)
{
    memset(d, 0, sizeof(*d));
    Globals g = {0}, stack[4];
    int gsp = 0;
    uint32_t usages[MAX_USAGES];
    int nusages = 0;
    uint32_t umin = 0, umax = 0;
    int have_umin = 0, have_umax = 0;
    uint16_t app_stack[MAX_DEPTH];
    int depth = 0;
    uint16_t app = 0;

    size_t i = 0;
    while (i < len) {
        uint8_t p = desc[i++];
        if (p == 0xFE) { /* long item: size, tag, data */
            if (i + 2 > len)
                return -1;
            i += 2 + desc[i];
            continue;
        }
        int size = p & 3;
        if (size == 3)
            size = 4;
        int type = (p >> 2) & 3;
        int tag = (p >> 4) & 0xF;
        if (i + (size_t)size > len)
            return -1;
        uint32_t v = 0;
        for (int b = 0; b < size; b++)
            v |= (uint32_t)desc[i + b] << (8 * b);
        i += size;

        if (type == 1) { /* global */
            switch (tag) {
            case 0x0: g.usage_page = (uint16_t)v; break;
            case 0x1: g.lmin = sign_extend(v, size); break;
            case 0x2: g.lmax = sign_extend(v, size); break;
            case 0x7: g.report_size = (uint8_t)v; break;
            case 0x8: g.report_id = (uint8_t)v; d->has_ids = 1; break;
            case 0x9: g.report_count = (uint16_t)v; break;
            case 0xA: if (gsp < 4) stack[gsp++] = g; break;
            case 0xB: if (gsp > 0) g = stack[--gsp]; break;
            default: break;
            }
            continue;
        }
        if (type == 2) { /* local */
            uint32_t full = size == 4 ? v : ((uint32_t)g.usage_page << 16) | v;
            switch (tag) {
            case 0x0: if (nusages < MAX_USAGES) usages[nusages++] = full; break;
            case 0x1: umin = full; have_umin = 1; break;
            case 0x2: umax = full; have_umax = 1; break;
            default: break;
            }
            continue;
        }
        if (type != 0)
            continue; /* reserved */

        /* main item */
        if (tag == 0xA) { /* collection */
            if (depth < MAX_DEPTH)
                app_stack[depth++] = app;
            if (v == 1 && nusages > 0 && (usages[0] >> 16) == 0x01)
                app = (uint16_t)usages[0];
        } else if (tag == 0xC) { /* end collection */
            if (depth > 0)
                app = app_stack[--depth];
        } else if (tag == 0x8 || tag == 0x9 || tag == 0xB) {
            uint16_t *bits = tag == 0x8 ? d->in_bits : tag == 0x9 ? d->out_bits : d->feat_bits;
            uint32_t total = (uint32_t)g.report_size * g.report_count;
            if (tag == 0x8 && !(v & 1) && g.report_size > 0 && g.report_size <= 32) {
                HidField f;
                memset(&f, 0, sizeof(f));
                f.report_id = g.report_id;
                f.bit_size = g.report_size;
                f.flags = (uint8_t)v;
                f.usage_page = g.usage_page;
                f.app = app;
                f.lmin = g.lmin;
                f.lmax = g.lmax;
                if (f.lmax < f.lmin) /* lmax written unsigned */
                    f.lmax = (int32_t)((uint32_t)f.lmax & ((g.report_size < 32) ? ((1u << g.report_size) - 1) : 0xFFFFFFFFu));
                if (v & 2) { /* variable: one field per element */
                    for (int e = 0; e < g.report_count; e++) {
                        uint32_t u;
                        if (e < nusages)
                            u = usages[e];
                        else if (have_umin && umin + (uint32_t)(e - nusages) <= (have_umax ? umax : 0xFFFFFFFFu))
                            u = umin + (uint32_t)(e - nusages);
                        else if (nusages > 0)
                            u = usages[nusages - 1];
                        else
                            u = ((uint32_t)g.usage_page << 16);
                        f.usage_page = (uint16_t)(u >> 16);
                        f.usage = (uint16_t)u;
                        f.count = 1;
                        f.bit_off = (uint16_t)(bits[g.report_id] + e * g.report_size);
                        add_field(d, &f);
                    }
                } else { /* array */
                    uint32_t lo = have_umin ? umin : (nusages ? usages[0] : ((uint32_t)g.usage_page << 16));
                    uint32_t hi = have_umax ? umax : (nusages ? usages[nusages - 1] : lo);
                    f.usage_page = (uint16_t)(lo >> 16);
                    f.usage_min = (uint16_t)lo;
                    f.usage_max = (uint16_t)hi;
                    f.count = (uint8_t)(g.report_count > 255 ? 255 : g.report_count);
                    f.bit_off = bits[g.report_id];
                    add_field(d, &f);
                }
            }
            bits[g.report_id] = (uint16_t)(bits[g.report_id] + total);
        }
        nusages = 0;
        have_umin = have_umax = 0;
    }
    return 0;
}

static uint32_t get_bits(const uint8_t *data, size_t len, unsigned off, unsigned size)
{
    uint32_t v = 0;
    for (unsigned b = 0; b < size; b++) {
        unsigned bit = off + b;
        if (bit / 8 >= len)
            break;
        if (data[bit / 8] & (1u << (bit % 8)))
            v |= 1u << b;
    }
    return v;
}

static void add_key(HidInput *in, uint16_t usage)
{
    if (usage == 0 || usage == 1 || in->nkeys >= 8) /* 0 none, 1 rollover error */
        return;
    in->keys[in->nkeys++] = (uint8_t)usage;
}

int hid_decode(const HidDesc *d, const uint8_t *report, size_t len, HidInput *in)
{
    memset(in, 0, sizeof(*in));
    uint8_t id = 0;
    if (d->has_ids) {
        if (len < 1)
            return -1;
        id = report[0];
        report++;
        len--;
    }
    int known = 0;
    for (int i = 0; i < d->nfields; i++) {
        const HidField *f = &d->field[i];
        if (f->report_id != id)
            continue;
        known = 1;
        if (f->count == 1) {
            uint32_t raw = get_bits(report, len, f->bit_off, f->bit_size);
            int32_t val = f->lmin < 0 ? (int32_t)(f->bit_size < 32 && (raw & (1u << (f->bit_size - 1)))
                                                      ? raw | ~((1u << f->bit_size) - 1)
                                                      : raw)
                                      : (int32_t)raw;
            if (f->usage_page == 0x01 && (f->usage == 0x30 || f->usage == 0x31)) {
                /* Prefer a mouse application's axes over a joystick's in the same report. */
                if (in->xy_seen && in->app == HID_APP_MOUSE && f->app != HID_APP_MOUSE)
                    continue;
                in->xy_seen = 1;
                in->abs = !(f->flags & 4);
                in->app = f->app;
                if (f->usage == 0x30) {
                    in->x = val; in->x_min = f->lmin; in->x_max = f->lmax;
                } else {
                    in->y = val; in->y_min = f->lmin; in->y_max = f->lmax;
                }
            } else if (f->usage_page == 0x09 && f->usage >= 1 && f->usage <= 32) {
                in->buttons_seen = 1;
                in->buttons_app = f->app;
                if (raw)
                    in->buttons |= 1u << (f->usage - 1);
            } else if (f->usage_page == 0x07) {
                in->keys_seen = 1;
                if (raw)
                    add_key(in, f->usage);
            }
        } else if (f->usage_page == 0x07) { /* key array */
            in->keys_seen = 1;
            for (int e = 0; e < f->count; e++) {
                uint32_t raw = get_bits(report, len, f->bit_off + (unsigned)e * f->bit_size, f->bit_size);
                if ((int32_t)raw < f->lmin || (int32_t)raw > f->lmax)
                    continue;
                add_key(in, (uint16_t)(f->usage_min + (raw - (uint32_t)f->lmin)));
            }
        } else if (f->usage_page == 0x09) { /* button array (rare) */
            in->buttons_seen = 1;
            in->buttons_app = f->app;
            for (int e = 0; e < f->count; e++) {
                uint32_t raw = get_bits(report, len, f->bit_off + (unsigned)e * f->bit_size, f->bit_size);
                uint32_t b = f->usage_min + (raw - (uint32_t)f->lmin);
                if (raw && b >= 1 && b <= 32)
                    in->buttons |= 1u << (b - 1);
            }
        }
    }
    return known ? 0 : -1;
}

void hid_field_str(const HidField *f, char *buf, size_t size)
{
    if (f->count == 1)
        snprintf(buf, size, "id=%u off=%u size=%u page=%04x usage=%04x %s%s app=%02x log=[%d,%d]",
                 f->report_id, f->bit_off, f->bit_size, f->usage_page, f->usage,
                 (f->flags & 4) ? "rel" : "abs", (f->flags & 2) ? "" : " array", f->app, (int)f->lmin,
                 (int)f->lmax);
    else
        snprintf(buf, size, "id=%u off=%u size=%u x%u page=%04x usages=%04x-%04x array app=%02x log=[%d,%d]",
                 f->report_id, f->bit_off, f->bit_size, f->count, f->usage_page, f->usage_min, f->usage_max,
                 f->app, (int)f->lmin, (int)f->lmax);
}
