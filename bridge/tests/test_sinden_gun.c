/*
 * ps5-lightgun - host test of the Sinden serial protocol against a simulated gun.
 * Known answers: sindenrs src/protocol/auth.rs tests (@ 9c287a7, MIT).
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <string.h>

#include "../sha256.h"
#include "../sinden_gun.h"

static int fails;
static void check(int ok, const char *what)
{
    printf("%-44s %s\n", what, ok ? "PASS" : "FAIL");
    fails += !ok;
}
static void hex(const uint8_t *b, char *out)
{
    for (int i = 0; i < 32; i++)
        sprintf(out + 2 * i, "%02x", b[i]);
}

/* simulated gun: answers 110+nonce, 109, our answer; records every write's size */
typedef struct {
    uint8_t out[256];
    int out_n, out_pos;
    uint8_t challenge[32];
    int stage, accepted, writes, split_110, bad_secret;
    int ignore_first; /* firmware 2.1 behaviour: the first 110 and the first 109 get no answer */
    int seen110, seen109;
    uint8_t log[64][8];
    int log_n;
} Sim;

static void push(Sim *s, const uint8_t *b, int n)
{
    memcpy(s->out + s->out_n, b, (size_t)n);
    s->out_n += n;
}
static int sim_write(void *ctx, const uint8_t *b, int n)
{
    Sim *s = ctx;
    s->writes++;
    if (n == 7 && b[0] == 0xAA && b[6] == 0xBB && s->log_n < 64)
        memcpy(s->log[s->log_n++], b, 7);
    if (b[0] == 0xAA && b[1] == 110) {
        if (n != 39) {
            s->split_110 = 1;
            return n;
        }
        if (s->ignore_first && s->seen110++ == 0)
            return n;
        uint8_t r[32];
        sg_gun_response(b + 7, r);
        if (s->bad_secret)
            r[0] ^= 1;
        push(s, r, 32);
    } else if (b[0] == 0xAA && b[1] == 109 && s->ignore_first && s->seen109++ == 0) {
        return n;
    } else if (b[0] == 0xAA && b[1] == 109) {
        for (int i = 0; i < 32; i++)
            s->challenge[i] = (uint8_t)(i * 7 + 3);
        push(s, s->challenge, 32);
        s->stage = 2;
    } else if (s->stage == 2 && n == 32) {
        uint8_t want[32];
        sg_host_response(s->challenge, want);
        s->accepted = memcmp(want, b, 32) == 0;
        push(s, (const uint8_t *)(s->accepted ? "true\n" : "false"), 5);
        s->stage = 3;
    }
    return n;
}
static int sim_read(void *ctx, uint8_t *b, int n, int timeout_ms)
{
    (void)timeout_ms;
    Sim *s = ctx;
    int k = s->out_n - s->out_pos;
    if (k > n)
        k = n;
    memcpy(b, s->out + s->out_pos, (size_t)k);
    s->out_pos += k;
    return k;
}
static void sim_sleep(void *ctx, int ms)
{
    (void)ctx;
    (void)ms;
}

static unsigned g_clock;
static unsigned sim_now(void *ctx)
{
    (void)ctx;
    return g_clock += 5;
}

static int g_btn_calls, g_other;
static uint8_t g_s1, g_s2;
static void on_btn(void *c, uint8_t s1, uint8_t s2, uint8_t e)
{
    (void)c;
    (void)e;
    g_btn_calls++;
    g_s1 = s1;
    g_s2 = s2;
}
static void on_other(void *c, uint8_t b)
{
    (void)c;
    (void)b;
    g_other++;
}

int main(void)
{
    char h[65];
    uint8_t d[32];
    Sha256 s;
    sha256_init(&s);
    sha256_update(&s, "abc", 3);
    sha256_final(&s, d);
    hex(d, h);
    check(!strcmp(h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "sha256(\"abc\")");
    uint8_t zero[32] = {0};
    sg_gun_response(zero, d);
    hex(d, h);
    check(!strcmp(h, "bd974c0b63df85db34e5e5e74e719665a02a915f294b000a64525dc082dfc054"), "gun response (sindenrs known answer)");
    uint8_t seq[32];
    for (int i = 0; i < 32; i++)
        seq[i] = (uint8_t)i;
    sg_host_response(seq, d);
    hex(d, h);
    check(!strcmp(h, "97e26ae6b25bab57de9d06710576ec17d89606e34ea2c4b23aad33858f39f003"), "host response (sindenrs known answer)");

    Sim sim = {0};
    SgPort p = {sim_write, sim_read, sim_sleep, sim_now, &sim};
    char why[96];
    int ms[3];
    uint8_t nonce[32];
    for (int i = 0; i < 32; i++)
        nonce[i] = (uint8_t)(200 - i);
    int r = sg_handshake(&p, nonce, 2000, ms, why, sizeof(why));
    check(r == 0 && sim.accepted && !sim.split_110, "handshake with simulated gun");
    sim.log_n = 0;
    sg_start(&p);
    int ok = sim.log_n == 4 && sim.log[0][1] == 50 && sim.log[1][1] == 183 && sim.log[2][1] == 121 &&
             sim.log[3][1] == 121;
    check(ok, "start sequence 50, 183, 121, 121");

    Sim slow = {0};
    slow.ignore_first = 1;
    SgPort ps2 = {sim_write, sim_read, sim_sleep, sim_now, &slow};
    r = sg_handshake(&ps2, nonce, 2000, ms, why, sizeof(why));
    check(r == 0 && slow.accepted, "handshake when first 110/109 are ignored");

    Sim bad = {0};
    bad.bad_secret = 1;
    SgPort pb = {sim_write, sim_read, sim_sleep, sim_now, &bad};
    r = sg_handshake(&pb, nonce, 2000, ms, why, sizeof(why));
    check(r != 0 && strstr(why, "wrong"), "wrong gun answer rejected");

    uint8_t f[7];
    sg_position(40000, -5, f);
    check(f[1] == 40 && f[2] == 0x7f && f[3] == 0xff && f[4] == 0 && f[5] == 0, "position frame clamped, big-endian");

    SgParser ps = {0};
    uint8_t ev1[] = {200, 0xFE, 0x01};
    uint8_t ev2[] = {0x02, 0x96, 0xFE, 0x00, 0x00, 0x96};
    sg_feed(&ps, ev1, sizeof(ev1), on_btn, on_other, NULL);
    check(g_btn_calls == 0 && g_other == 1, "split button report waits");
    sg_feed(&ps, ev2, sizeof(ev2), on_btn, on_other, NULL);
    check(g_btn_calls == 2 && g_s1 == 0 && g_s2 == 0 && g_other == 1, "button reports parsed");

    printf(fails ? "%d sinden gun tests FAILED\n" : "all sinden gun tests passed\n", fails);
    return fails != 0;
}
