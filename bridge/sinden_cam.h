/*
 * ps5-lightgun - Sinden camera in the bridge: UVC streaming over libSceUsbd iso transfers, the border tracker
 * on every frame, the aim handed to gun.c, and calibration of the gun's line of sight.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef SINDEN_CAM_H
#define SINDEN_CAM_H

#include <stdint.h>

#include "sinden_vision.h"

/* Called from the tracker thread for every frame. */
typedef void (*scam_aim_fn)(const SvResult *r);

void scam_init(scam_aim_fn on_aim);
/* Looks for a Sinden camera and starts streaming. Returns 1 when streaming afterwards. */
int scam_scan(void);
int scam_is_open(void);
/* True when the stream died (camera unplugged); call scam_close then. */
int scam_lost(void);
/* Stops resubmitting transfers and lets them drain. Never cancels or changes the alt setting: that crashed
 * inside libSceUsbd (docs/sinden.md). */
void scam_close(const char *why);

/* Calibration (RL_OP_SCAL): step 0 start, 1..8 a shot at screen point (u, v), 0xFE cancel, 0xFF save.
 * Returns >= 0 when accepted, -1 border not seen in the last 150 ms, -2 too few shots, -3 no camera,
 * -4 the gun pointed more than 20 % of the screen away from the target. */
int scam_cal(uint8_t step, float u, float v);

/* One log line of tracking statistics since the last call. */
void scam_log_stats(void);

#endif
