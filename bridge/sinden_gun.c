/*
 * ps5-lightgun - Sinden gun serial protocol (see sinden_gun.h for the sources).
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "sinden_gun.h"

#include <stdio.h>
#include <string.h>

#include "sha256.h"

/* sindenrs src/protocol/auth.rs:15-16 (MIT): "Both secrets are fixed constants present in every driver build
 * since V1.08; there is no per-device key." Used for interoperability. */
static const char GUN_SECRET[] = "SindenLightgun364294735243894HaveANiceDay";
static const char HOST_SECRET[] = "60341663085532170074617363215964";

enum { CMD_POSITION = 40, CMD_SECONDARY_SERIAL_ON = 50, CMD_AUTH_HOST = 109, CMD_AUTH_GUN = 110,
       CMD_STREAM_START = 121, CMD_LOW_RESOURCE = 183 };

void sg_gun_response(const uint8_t nonce[32], uint8_t out[32])
{
    Sha256 s;
    sha256_init(&s);
    sha256_update(&s, nonce, 32);
    sha256_update(&s, GUN_SECRET, sizeof(GUN_SECRET) - 1);
    sha256_final(&s, out);
}

void sg_host_response(const uint8_t challenge[32], uint8_t out[32])
{
    Sha256 s;
    sha256_init(&s);
    sha256_update(&s, challenge, 32);
    sha256_update(&s, HOST_SECRET, sizeof(HOST_SECRET) - 1);
    sha256_final(&s, out);
}

void sg_frame(uint8_t cmd, uint8_t p1, uint8_t p2, uint8_t p3, uint8_t p4, uint8_t out[7])
{
    out[0] = 0xAA;
    out[1] = cmd;
    out[2] = p1;
    out[3] = p2;
    out[4] = p3;
    out[5] = p4;
    out[6] = 0xBB;
}

void sg_position(int x, int y, uint8_t out[7])
{
    x = x < 0 ? 0 : x > 32767 ? 32767 : x;
    y = y < 0 ? 0 : y > 32767 ? 32767 : y;
    sg_frame(CMD_POSITION, (uint8_t)(x >> 8), (uint8_t)x, (uint8_t)(y >> 8), (uint8_t)y, out);
}

static int send_all(const SgPort *p, const uint8_t *b, int n)
{
    return p->write(p->ctx, b, n) == n ? 0 : -1;
}

/* n bytes within timeout_ms in all (real clock); returns bytes read. *ms: time until the last byte, -1 if short. */
static int read_exact_t(const SgPort *p, uint8_t *b, int n, int timeout_ms, int *ms)
{
    unsigned t0 = p->now_ms(p->ctx);
    int got = 0;
    for (;;) {
        int elapsed = (int)(p->now_ms(p->ctx) - t0);
        if (got >= n || elapsed >= timeout_ms)
            break;
        int r = p->read(p->ctx, b + got, n - got, timeout_ms - elapsed);
        if (r < 0)
            break;
        got += r;
    }
    if (ms)
        *ms = got == n ? (int)(p->now_ms(p->ctx) - t0) : -1;
    return got;
}

static int read_exact(const SgPort *p, uint8_t *b, int n, int timeout_ms)
{
    return read_exact_t(p, b, n, timeout_ms, NULL);
}

int sg_query(const SgPort *p, uint8_t cmd, uint8_t *reply, int n, int timeout_ms)
{
    sg_drain(p);
    uint8_t f[7];
    sg_frame(cmd, 0, 0, 0, 0, f);
    if (send_all(p, f, 7) != 0)
        return -1;
    return read_exact(p, reply, n, timeout_ms);
}

void sg_drain(const SgPort *p)
{
    uint8_t junk[64];
    for (int i = 0; i < 50 && p->read(p->ctx, junk, sizeof(junk), 30) > 0; i++)
        ;
}

void sg_unwedge(const SgPort *p)
{
    uint8_t zero[32] = {0};
    p->write(p->ctx, zero, sizeof(zero));
    p->sleep_ms(p->ctx, 500);
    sg_drain(p);
}

/* Firmware 2.1 ignores an auth command sent right after other traffic (seen on the console: a 110 sent ~30 ms after the
 * previous reply got no answer, one sent ~0.5 s after the previous write was answered in 340 ms; the 109 sent
 * right after leg 1 got nothing). The vendor driver sleeps 50-200 ms between commands (sindenrs
 * docs/notes.md). So: a pause before each auth command, and a resend when it is not answered. */
#define SG_SETTLE_MS 250
#define SG_TRIES 3

/* Sends msg (one write), reads n bytes; up to SG_TRIES attempts of try_ms each, each after a pause and a drain
 * (an answer to an earlier attempt that arrives late is thrown away by that drain). */
static int ask(const SgPort *p, const uint8_t *msg, int len, uint8_t *reply, int n, int try_ms, int *ms, int *tries)
{
    int got = 0;
    for (*tries = 1; *tries <= SG_TRIES; ++*tries) {
        p->sleep_ms(p->ctx, SG_SETTLE_MS);
        sg_drain(p);
        if (send_all(p, msg, len) != 0)
            return -1;
        got = read_exact_t(p, reply, n, try_ms, ms);
        if (got == n)
            return got;
    }
    *tries = SG_TRIES;
    return got;
}

int sg_handshake(const SgPort *p, const uint8_t nonce[32], int timeout_ms, int ms[3], char *why, size_t why_len)
{
    ms[0] = ms[1] = ms[2] = -1;
    int try_ms = timeout_ms / SG_TRIES;
    int tries = 0;
    /* leg 1: we challenge the gun. Command and nonce in ONE write: a 110 without its 32 bytes in the same USB
     * packet leaves the firmware waiting for them and deaf to everything else (sindenrs docs/notes.md). */
    uint8_t msg[7 + 32];
    sg_frame(CMD_AUTH_GUN, 0, 0, 0, 0, msg);
    memcpy(msg + 7, nonce, 32);
    uint8_t resp[32], want[32];
    int got = ask(p, msg, sizeof(msg), resp, 32, try_ms, &ms[0], &tries);
    if (got < 0) {
        snprintf(why, why_len, "write of command 110 failed");
        return -1;
    }
    if (got != 32) {
        snprintf(why, why_len, "gun answered %d of 32 bytes to command 110 (%d tries)", got, tries);
        return -1;
    }
    sg_gun_response(nonce, want);
    if (memcmp(resp, want, 32) != 0) {
        snprintf(why, why_len, "gun's answer to our nonce is wrong (try %d)", tries);
        return -1;
    }
    int tries1 = tries;
    /* leg 2: the gun challenges us */
    uint8_t f[7];
    sg_frame(CMD_AUTH_HOST, 0, 0, 0, 0, f);
    uint8_t challenge[32];
    got = ask(p, f, 7, challenge, 32, try_ms, &ms[1], &tries);
    if (got < 0) {
        snprintf(why, why_len, "write of command 109 failed");
        return -1;
    }
    if (got != 32) {
        snprintf(why, why_len, "gun sent %d of 32 challenge bytes (%d tries; leg 1 took %d)", got, tries, tries1);
        return -1;
    }
    int tries2 = tries;
    uint8_t answer[32];
    sg_host_response(challenge, answer);
    if (send_all(p, answer, 32) != 0) {
        snprintf(why, why_len, "write of our answer failed");
        return -1;
    }
    uint8_t verdict[5] = {0};
    got = read_exact_t(p, verdict, 4, timeout_ms, &ms[2]);
    if (got < 4 || memcmp(verdict, "true", 4) != 0) {
        snprintf(why, why_len, "gun did not accept us (%d bytes: %.*s)", got, got, (const char *)verdict);
        return -1;
    }
    sg_drain(p);
    snprintf(why, why_len, "ok (leg 1 try %d, leg 2 try %d)", tries1, tries2);
    return 0;
}

int sg_start(const SgPort *p)
{
    uint8_t f[7];
    sg_frame(CMD_SECONDARY_SERIAL_ON, 0, 0, 0, 0, f);
    if (send_all(p, f, 7) != 0)
        return -1;
    sg_frame(CMD_LOW_RESOURCE, 0, 0, 0, 0, f);
    if (send_all(p, f, 7) != 0)
        return -1;
    sg_frame(CMD_STREAM_START, 0, 0, 0, 0, f);
    if (send_all(p, f, 7) != 0)
        return -1;
    p->sleep_ms(p->ctx, 150);
    return send_all(p, f, 7);
}

void sg_feed(SgParser *ps, const uint8_t *b, int n, sg_buttons_fn on_buttons, sg_byte_fn on_other, void *ctx)
{
    for (int i = 0; i < n; i++) {
        if (ps->n > 0) {
            ps->pend[ps->n++] = b[i];
            if (ps->n == 4) {
                if (on_buttons)
                    on_buttons(ctx, ps->pend[1], ps->pend[2], ps->pend[3]);
                ps->n = 0;
            }
        } else if (b[i] == 0xFE) {
            ps->pend[0] = 0xFE;
            ps->n = 1;
        } else if (on_other) {
            on_other(ctx, b[i]);
        }
    }
}
