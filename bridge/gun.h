/*
 * ps5-lightgun - find, claim and read the RS3 Reaper over libSceUsbd.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef REAPERD_GUN_H
#define REAPERD_GUN_H

#include <stdint.h>

#include "../common/reaper_link.h"
#include "sinden_vision.h"

typedef struct GunConfig {
    int probe;          /* verbose: list every device, dump descriptors and raw reports */
    uint16_t vid, pid;  /* match this VID:PID too (0 = by name only) */
} GunConfig;

void gun_init(const GunConfig *cfg);

/* Looks for a Reaper and opens it. Returns 1 when one is open afterwards. */
int gun_scan(void);
int gun_is_open(void);
/* True when the reader threads gave up (unplugged); call gun_close then. */
int gun_lost(void);
void gun_close(const char *why);

/* Sinden: the open gun is one; camera streaming on/off; aim per camera frame; calibration result. */
int gun_is_sinden(void);
/* The Sinden handshake has finished (or failed): the camera starts only then . */
int gun_sinden_settled(void);
void gun_set_camera(int on);
void gun_set_aim(const SvResult *r);
void gun_set_cal_result(uint8_t seq, int result);

/* Copies the current state; returns 1 if it changed since the last call. */
int gun_snapshot(RlState *out);

/* Calibration byte (0x66, 0xB1..0xB6): sends {0xAA, step}. Returns >= 0 on success. */
int gun_cal(uint8_t step);
/* Raw bytes to the CDC serial interface ("Z5" = recoil). */
int gun_serial(const uint8_t *data, int len);

#endif
