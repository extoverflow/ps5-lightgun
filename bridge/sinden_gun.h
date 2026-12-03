/*
 * ps5-lightgun - Sinden gun serial protocol: handshake, start, positions, button events.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Protocol from sindenrs (https://github.com/schlarpc/sindenrs @ 9c287a7, MIT, Copyright (c) 2026 Chaz Schlarp):
 * src/protocol/mod.rs (7-byte frames AA cmd p1 p2 p3 p4 BB, commands, positions 0..32767 big-endian),
 * src/protocol/auth.rs:15-16 (the two fixed handshake constants), src/gun.rs:237-297 (handshake order, command
 * and nonce in one write, start twice 150 ms apart), src/gun.rs:386-424 (command 50 enables button reports,
 * low-resource mode off), src/protocol/event.rs (FE s1 s2 96 button reports, bit 0 of s1 = trigger).
 * I/O goes through SgPort so the exchange can be tested against a simulated gun on the host.
 */
#ifndef SINDEN_GUN_H
#define SINDEN_GUN_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int (*write)(void *ctx, const uint8_t *b, int n);          /* bytes written, < 0 on error */
    int (*read)(void *ctx, uint8_t *b, int n, int timeout_ms); /* bytes read, 0 on timeout, < 0 on error */
    void (*sleep_ms)(void *ctx, int ms);
    unsigned (*now_ms)(void *ctx); /* monotonic milliseconds */
    void *ctx;
} SgPort;

/* SHA256(nonce || gun constant): what the gun must answer to our nonce. */
void sg_gun_response(const uint8_t nonce[32], uint8_t out[32]);
/* SHA256(challenge || host constant): what we answer to the gun's challenge. */
void sg_host_response(const uint8_t challenge[32], uint8_t out[32]);

void sg_frame(uint8_t cmd, uint8_t p1, uint8_t p2, uint8_t p3, uint8_t p4, uint8_t out[7]);
/* Position frame (command 40), x/y clamped to 0..32767. */
void sg_position(int x, int y, uint8_t out[7]);

/* Both legs of the handshake, waiting up to timeout_ms for each answer. ms[0..2] = time until the gun's answer,
 * its challenge, its verdict (-1 = not reached). Returns 0, or -1 with a reason in why. */
int sg_handshake(const SgPort *p, const uint8_t nonce[32], int timeout_ms, int ms[3], char *why, size_t why_len);
/* Plain query: sends cmd, reads n reply bytes within timeout_ms. Returns bytes read. */
int sg_query(const SgPort *p, uint8_t cmd, uint8_t *reply, int n, int timeout_ms);
/* Button reports on (50), low-resource mode off (183), start streaming (121, twice, 150 ms apart). */
int sg_start(const SgPort *p);
/* Reads and discards whatever is pending. */
void sg_drain(const SgPort *p);
/* Unblocks a gun left waiting for an auth payload: 32 bytes in one write, then a drain (sindenrs unwedge). */
void sg_unwedge(const SgPort *p);

/* Incremental parser of the gun's event bytes. */
typedef struct {
    uint8_t pend[4];
    int n;
} SgParser;
typedef void (*sg_buttons_fn)(void *ctx, uint8_t s1, uint8_t s2, uint8_t extra);
typedef void (*sg_byte_fn)(void *ctx, uint8_t b);
void sg_feed(SgParser *ps, const uint8_t *b, int n, sg_buttons_fn on_buttons, sg_byte_fn on_other, void *ctx);

#endif
