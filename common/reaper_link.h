/*
 * ps5-lightgun - localhost UDP link between the reaperd bridge payload and titles.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The bridge runs outside the title sandbox, owns the gun over libSceUsbd and
 * publishes its state; titles cannot reach USB, so they read this instead.
 *
 *   UDP 127.0.0.1:47011  bridge -> title  RlState, on every report and every 50 ms
 *   UDP 127.0.0.1:47012  title  -> bridge RlCommand (the bridge replies to the sender)
 *   TCP 0.0.0.0:47013    bridge -> PC     text log stream (nc <ps5> 47013)
 *
 * Plain C, little-endian, packed by construction (all fields naturally aligned).
 */
#ifndef REAPER_LINK_H
#define REAPER_LINK_H

#include <stdint.h>

#define RL_PORT_STATE 47011
#define RL_PORT_CMD 47012
#define RL_PORT_LOG 47013

#define RL_STATE_MAGIC 0x31525052u /* "RPR1" */
#define RL_CMD_MAGIC 0x31435052u   /* "RPC1" */

/* RlState.flags */
#define RL_F_GUN 0x0001u        /* a Reaper is open and claimed */
#define RL_F_ABS 0x0002u        /* x/y came from absolute axes */
#define RL_F_CAL_OUT 0x0004u    /* a way to send calibration bytes was found */
#define RL_F_SERIAL 0x0008u     /* the CDC serial interface is claimed */
#define RL_F_BOOT_ONLY 0x0010u  /* reports look like boot-protocol (relative) mouse */
#define RL_F_SINDEN 0x0020u     /* the gun is a Sinden: x/y come from the bridge's camera tracker, range 0..32767
                                 * = the screen's outer edge (values outside mean off screen) */
#define RL_F_CAMERA 0x0040u     /* the Sinden camera is streaming */
#define RL_F_TRACK 0x0080u      /* the border was found in the latest frame: x/y are current */
#define RL_F_OFFSCREEN 0x0100u  /* the gun points beside the screen (border cut by the camera frame or aim outside) */

/* RlState.buttons: the Reaper's controls, the same for players 1-4. */
#define RL_B_TRIGGER 0x0001u    /* BTN_LEFT */
#define RL_B_THUMB 0x0002u      /* BTN_RIGHT */
#define RL_B_PALM 0x0004u       /* BTN_MIDDLE */
#define RL_B_FRONT1 0x0008u     /* KEY_1..4 (start) */
#define RL_B_FRONT2 0x0010u     /* KEY_5..8 (coin / calibrate) */
#define RL_B_STICK 0x0020u      /* stick press */
#define RL_B_UP 0x0040u
#define RL_B_DOWN 0x0080u
#define RL_B_LEFT 0x0100u
#define RL_B_RIGHT 0x0200u
#define RL_B_ESC 0x0400u        /* front button 2 held */

typedef struct RlState {
    uint32_t magic;     /* RL_STATE_MAGIC */
    uint32_t seq;       /* bumps on every packet */
    uint32_t flags;     /* RL_F_* */
    uint32_t buttons;   /* RL_B_* */
    int32_t x, y;       /* raw axis values as reported by the gun */
    int32_t x_min, x_max, y_min, y_max; /* logical range of x/y from the report descriptor */
    uint32_t reports;   /* input reports read since the gun was opened */
    uint32_t errors;    /* transfer errors since the gun was opened */
    uint16_t vid, pid;
    uint8_t player;     /* 1-4 from the product string, 0 unknown */
    uint8_t cal_step;   /* Reaper: last calibration byte sent (0x66, 0xB1..0xB6); Sinden: last RL_OP_SCAL sequence */
    int16_t cal_result; /* result of the last calibration write (>=0 ok) */
    uint64_t age_us;    /* time since the last input report */
    uint8_t keys[8];    /* last keyboard usages seen (debug) */
    uint8_t rep_len[4]; /* length of the last raw input report per report ID (0 = no ID / other) */
    uint8_t rep[4][12]; /* the last raw input report per report ID, first 12 bytes (button test screen) */
} RlState;

/* RlCommand.op */
#define RL_OP_HELLO 1   /* title announces itself: state goes to the sender's address too */
#define RL_OP_CAL 2     /* arg = 0x66, 0xB1..0xB6: send {0xAA, arg} to the gun */
#define RL_OP_SERIAL 3  /* data[0..len) = ASCII bytes for the CDC serial port (e.g. "Z5") */
#define RL_OP_QUIT 4    /* bridge exits (a new instance sends this to the old one) */
#define RL_OP_LOG 5     /* data[0..len) = text from the title, written to the bridge log */
#define RL_OP_SCAL 6    /* Sinden calibration. arg: 0 start, 1..8 shot at a target, 0xFE cancel, 0xFF save.
                         * data[0..1], data[2..3] = target x, y (little-endian, 0..65535 of the screen),
                         * data[4] = sequence number, echoed in RlState.cal_step; RlState.cal_result is >= 0 when
                         * accepted, -1 = border not seen at that moment, -2 = too few shots, -3 = no camera,
                         * -4 = the gun pointed far from the target */

typedef struct RlCommand {
    uint32_t magic; /* RL_CMD_MAGIC */
    uint8_t op;
    uint8_t arg;
    uint8_t len;
    uint8_t reserved;
    uint8_t data[24];
} RlCommand;

#ifdef __cplusplus
static_assert(sizeof(RlState) == 128, "RlState layout");
static_assert(sizeof(RlCommand) == 32, "RlCommand layout");
#else
_Static_assert(sizeof(RlState) == 128, "RlState layout");
_Static_assert(sizeof(RlCommand) == 32, "RlCommand layout");
#endif

#endif
