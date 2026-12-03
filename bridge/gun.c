/*
 * ps5-lightgun - find, claim and read the RS3 Reaper (or a Sinden Lightgun's buttons) over libSceUsbd.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What the gun is and which bytes it takes: docs/protocol.md. Button and key
 * assignments per player follow Batocera's retroshooter-guns-add
 * (batocera.linux @ f0356f5, package/batocera/controllers/guns/retroshooter-guns,
 * GPL-3.0). Descriptors are fetched raw with control transfers and parsed here,
 * so nothing depends on libSceUsbd's descriptor struct layouts.
 */
#include "gun.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "hidparse.h"
#include "sinden_gun.h"
#include "log.h"
#include "usbd.h"

#define MAX_IFACES 8
#define REPORT_MAX 64
#define CTRL_TIMEOUT 500
#define READ_TIMEOUT 100
#define LOST_AFTER_ERRORS 20
#define PROBE_REPORT_LINES 4000
#define RUN_REPORT_LINES 24
#define BUTTON_EVENT_LINES 3000 /* button/key changes are always logged (aim-only changes are not) */
#define MOUSE_PREFERRED_US 500000

/* HID keyboard usages (HID Usage Tables 1.5, section 10). */
enum {
    K_A = 0x04, K_D = 0x07, K_F = 0x09, K_G = 0x0A, K_I = 0x0C, K_J = 0x0D, K_K = 0x0E,
    K_L = 0x0F, K_Q = 0x14, K_R = 0x15, K_S = 0x16, K_T = 0x17, K_U = 0x18, K_V = 0x19,
    K_W = 0x1A, K_X = 0x1B, K_Y = 0x1C, K_1 = 0x1E, K_ESC = 0x29,
    K_RIGHT = 0x4F, K_LEFT = 0x50, K_DOWN = 0x51, K_UP = 0x52,
};

/* Per player: front1, front2, stick press, up, down, left, right. */
static const uint8_t key_map[4][7] = {
    {K_1 + 0, K_1 + 4, K_Q, K_UP, K_DOWN, K_LEFT, K_RIGHT},
    {K_1 + 1, K_1 + 5, K_S, K_U, K_V, K_W, K_X},
    {K_1 + 2, K_1 + 6, K_T, K_R, K_F, K_D, K_G},
    {K_1 + 3, K_1 + 7, K_Y, K_I, K_K, K_J, K_L},
};
static const uint32_t key_bits[7] = {RL_B_FRONT1, RL_B_FRONT2, RL_B_STICK, RL_B_UP,
                                     RL_B_DOWN,   RL_B_LEFT,   RL_B_RIGHT};

typedef struct Iface {
    int num, cls, sub, proto;
    int ep_in, ep_in_mps, ep_in_type;
    int ep_out, ep_out_mps, ep_out_type;
    int rdesc_len;
    int claimed, detached;
    HidDesc desc;
    int desc_ok;
    uint8_t last[REPORT_MAX];
    int last_len;
    uint8_t last_by_id[4][REPORT_MAX]; /* per report ID, to tell button changes from aim changes */
    int last_by_id_len[4];
    int button_lines;
    int lines;
    pthread_t thread;
    int thread_on;
} Iface;

static GunConfig g_cfg;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static usbd_handle *g_h;
static Iface g_if[MAX_IFACES];
static int g_nif;
static int g_comm_if = -1, g_data_if = -1;
static volatile int g_stop, g_lost;
static RlState g_st;
static int g_dirty;
static uint64_t g_last_report_us, g_last_mouse_abs_us;
static uint32_t g_mouse_bits, g_key_bits, g_serial_bits;
static int g_logged_list;
static int g_sinden; /* the open gun is a Sinden: aim from the camera (gun_set_aim), buttons from its HID */

/* Sinden gun ids: sindenrs (https://github.com/schlarpc/sindenrs @ 9c287a7, MIT, src/ids.rs:4-40). */
static int is_sinden_gun(uint16_t vid, uint16_t pid)
{
    return vid == 0x16c0 && (pid == 0x0f01 || pid == 0x0f02 || pid == 0x0f38 || pid == 0x0f39);
}

/* Devices already looked at and not a Reaper, so a rescan does not reopen them. */
#define SEEN_MAX 32
static struct { uint16_t vid, pid; int bus, addr; } g_seen[SEEN_MAX];
static int g_nseen;
static long g_seen_count = -1;

static int seen_before(uint16_t vid, uint16_t pid, int bus, int addr)
{
    for (int i = 0; i < g_nseen; i++)
        if (g_seen[i].vid == vid && g_seen[i].pid == pid && g_seen[i].bus == bus && g_seen[i].addr == addr)
            return 1;
    return 0;
}

/* ------------------------------------------------------------ helpers */

static int ci_contains(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && hay[i] && ((hay[i] | 0x20) == (needle[i] | 0x20)))
            i++;
        if (i == n)
            return 1;
    }
    return 0;
}

static int get_string(usbd_handle *h, uint8_t idx, char *out, size_t size)
{
    out[0] = '\0';
    if (idx == 0)
        return 0;
    unsigned char buf[255];
    uint16_t lang = 0x0409;
    int r = U.control_transfer(h, 0x80, 6, (uint16_t)(0x0300 | idx), lang, buf, sizeof(buf), CTRL_TIMEOUT);
    if (r < 2) { /* ask for the device's first language and retry */
        if (U.control_transfer(h, 0x80, 6, 0x0300, 0, buf, sizeof(buf), CTRL_TIMEOUT) >= 4) {
            lang = (uint16_t)(buf[2] | buf[3] << 8);
            r = U.control_transfer(h, 0x80, 6, (uint16_t)(0x0300 | idx), lang, buf, sizeof(buf), CTRL_TIMEOUT);
        }
    }
    if (r < 2)
        return r < 0 ? r : -1;
    int len = buf[0] < r ? buf[0] : r;
    size_t o = 0;
    for (int i = 2; i + 1 < len && o + 1 < size; i += 2) {
        unsigned c = (unsigned)buf[i] | (unsigned)buf[i + 1] << 8;
        out[o++] = (c >= 32 && c < 127) ? (char)c : '?';
    }
    out[o] = '\0';
    return 0;
}

static void parse_config(const uint8_t *cfg, int len)
{
    g_nif = 0;
    g_comm_if = g_data_if = -1;
    Iface *cur = NULL;
    for (int i = 0; i + 2 <= len;) {
        int dl = cfg[i], dt = cfg[i + 1];
        if (dl < 2 || i + dl > len)
            break;
        const uint8_t *d = cfg + i;
        if (dt == 4 && dl >= 9) { /* interface; keep alternate setting 0 only */
            cur = NULL;
            if (d[3] == 0 && g_nif < MAX_IFACES) {
                cur = &g_if[g_nif++];
                memset(cur, 0, sizeof(*cur));
                cur->num = d[2];
                cur->cls = d[5];
                cur->sub = d[6];
                cur->proto = d[7];
                if (cur->cls == 0x02 && g_comm_if < 0)
                    g_comm_if = cur->num;
            }
        } else if (dt == 0x21 && dl >= 9 && cur && cur->cls == 3) { /* HID descriptor */
            if (d[6] == 0x22)
                cur->rdesc_len = d[7] | d[8] << 8;
        } else if (dt == 5 && dl >= 7 && cur) { /* endpoint */
            int addr = d[2], type = d[3] & 3, mps = (d[4] | d[5] << 8) & 0x7FF;
            if (addr & 0x80) {
                if (!cur->ep_in) {
                    cur->ep_in = addr; cur->ep_in_type = type; cur->ep_in_mps = mps;
                }
            } else if (!cur->ep_out) {
                cur->ep_out = addr; cur->ep_out_type = type; cur->ep_out_mps = mps;
            }
        }
        i += dl;
    }
    for (int i = 0; i < g_nif; i++)
        if (g_if[i].cls == 0x0A && g_if[i].ep_out_type == 2 && g_data_if < 0)
            g_data_if = i;
}

static const char *type_name(int t)
{
    static const char *n[] = {"ctrl", "iso", "bulk", "intr"};
    return n[t & 3];
}

/* ------------------------------------------------------------ reports */

static void apply_report(Iface *f, const uint8_t *buf, int len)
{
    uint64_t t = now_us();
    int changed = len != f->last_len || memcmp(buf, f->last, (size_t)len) != 0;
    int cap = g_cfg.probe ? PROBE_REPORT_LINES : RUN_REPORT_LINES;
    if (changed && f->lines < cap) {
        char pre[24];
        snprintf(pre, sizeof(pre), "if%d in ", f->num);
        log_hex(pre, buf, (size_t)len);
        if (++f->lines == cap)
            LOG("if%d: report log limit reached (%d lines)", f->num, cap);
    }
    /* A button event: anything but the axes changed. Report IDs: mouse = buttons byte only (bytes 2.. are X/Y);
     * keyboard, gamepad, others = any byte. Without IDs the first byte is the button byte. */
    int id = (f->desc_ok && f->desc.has_ids && len > 0 && buf[0] < 4) ? buf[0] : 0;
    int button_event = 0;
    {
        const uint8_t *prev = f->last_by_id[id];
        int plen = f->last_by_id_len[id];
        int is_mouse = f->desc_ok && f->desc.has_ids ? id == 1 : 0;
        if (is_mouse)
            button_event = len > 1 && (plen < 2 || prev[1] != buf[1]);
        else
            button_event = len != plen || memcmp(prev, buf, (size_t)len) != 0;
        memcpy(f->last_by_id[id], buf, (size_t)len);
        f->last_by_id_len[id] = len;
    }
    memcpy(f->last, buf, (size_t)len);
    f->last_len = len;

    HidInput in;
    int ok = f->desc_ok && hid_decode(&f->desc, buf, (size_t)len, &in) == 0;

    pthread_mutex_lock(&g_mu);
    g_st.reports++;
    {
        int id = (f->desc_ok && f->desc.has_ids && len > 0 && buf[0] < 4) ? buf[0] : 0;
        int n = len < (int)sizeof(g_st.rep[0]) ? len : (int)sizeof(g_st.rep[0]);
        memcpy(g_st.rep[id], buf, (size_t)n);
        g_st.rep_len[id] = (uint8_t)len;
    }
    g_last_report_us = t;
    if (ok) {
        if (in.xy_seen && !g_sinden) { /* a Sinden's own mouse x/y only means something with the vendor driver */
            if (!in.abs) {
                g_st.flags |= RL_F_BOOT_ONLY;
            } else if (in.app == HID_APP_MOUSE || in.app == 0 ||
                       t - g_last_mouse_abs_us > MOUSE_PREFERRED_US) {
                if (in.app == HID_APP_MOUSE)
                    g_last_mouse_abs_us = t;
                g_st.flags |= RL_F_ABS;
                g_st.flags &= ~RL_F_BOOT_ONLY;
                g_st.x = in.x; g_st.y = in.y;
                g_st.x_min = in.x_min; g_st.x_max = in.x_max;
                g_st.y_min = in.y_min; g_st.y_max = in.y_max;
            }
        }
        if (in.buttons_seen && (in.buttons_app == HID_APP_MOUSE || in.buttons_app == 0)) {
            g_mouse_bits = (in.buttons & 1 ? RL_B_TRIGGER : 0) | (in.buttons & 2 ? RL_B_THUMB : 0) |
                           (in.buttons & 4 ? RL_B_PALM : 0);
        }
        if (in.keys_seen) {
            uint32_t bits = 0;
            memset(g_st.keys, 0, sizeof(g_st.keys));
            for (int k = 0; k < in.nkeys; k++) {
                g_st.keys[k] = in.keys[k];
                if (in.keys[k] == K_ESC)
                    bits |= RL_B_ESC;
                for (int p = 0; p < 4; p++)
                    for (int b = 0; b < 7; b++)
                        if (in.keys[k] == key_map[p][b])
                            bits |= key_bits[b];
            }
            g_key_bits = bits;
        }
        g_st.buttons = g_mouse_bits | g_key_bits | g_serial_bits;
    }
    if (button_event && f->button_lines < BUTTON_EVENT_LINES) {
        char pre[64];
        snprintf(pre, sizeof(pre), "if%d btn id%d -> bits %04x keys %02x %02x %02x | ", f->num, id,
                 (unsigned)g_st.buttons, g_st.keys[0], g_st.keys[1], g_st.keys[2]);
        f->button_lines++;
        pthread_mutex_unlock(&g_mu);
        log_hex(pre, buf, (size_t)len);
        pthread_mutex_lock(&g_mu);
    }
    g_dirty = 1;
    pthread_mutex_unlock(&g_mu);
}

static void *reader(void *arg)
{
    Iface *f = arg;
    uint8_t buf[REPORT_MAX];
    int mps = f->ep_in_mps > 0 && f->ep_in_mps <= REPORT_MAX ? f->ep_in_mps : REPORT_MAX;
    int consecutive = 0;
    LOG("if%d: reader on ep 0x%02x (%s, %d bytes)", f->num, f->ep_in, type_name(f->ep_in_type), mps);
    while (!g_stop) {
        int got = 0;
        int r = f->ep_in_type == 2 ? U.bulk_transfer(g_h, (unsigned char)f->ep_in, buf, mps, &got, READ_TIMEOUT)
                                   : U.interrupt_transfer(g_h, (unsigned char)f->ep_in, buf, mps, &got, READ_TIMEOUT);
        if (r == 0 && got > 0) {
            consecutive = 0;
            apply_report(f, buf, got);
            continue;
        }
        if (r == 0 || usbd_is_timeout(r))
            continue;
        pthread_mutex_lock(&g_mu);
        g_st.errors++;
        pthread_mutex_unlock(&g_mu);
        if (consecutive == 0)
            LOG("if%d: transfer error 0x%08x", f->num, (unsigned)r);
        if (++consecutive >= LOST_AFTER_ERRORS) {
            LOG("if%d: %d errors in a row, giving up", f->num, consecutive);
            g_lost = 1;
            break;
        }
        usleep(5000);
    }
    return NULL;
}

/* ------------------------------------------------------------ Sinden serial (handshake, buttons, positions) */

static pthread_t g_sthread;
static int g_sthread_on;

/* The serial input is read by its own thread that always has one long (250 ms) bulk transfer open, the way a
 * PC's CDC driver keeps a read queued. Reading with short timeouts lost bytes: the handshake answer arrived as
 * 10 of 32 bytes. Bytes go into a ring buffer that ser_read takes from. */
#define SER_RING 4096
static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    uint8_t buf[SER_RING];
    unsigned head, tail; /* head = write, tail = read */
    unsigned overflow;
    volatile int dead;
} g_ser = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, {0}, 0, 0, 0, 0};
static volatile int g_ser_trace;      /* log every received chunk (during the handshake) */
static volatile int g_sinden_settled; /* handshake finished or given up: the camera may start */

/* Async reads: SER_NX bulk IN transfers always queued, no timeout, never cancelled (like Linux cdc-acm). Sync
 * reads with timeouts lost the gun's replies (the answer to the first 110 and the 109 challenge never
 * arrived, though the gun had sent them: it sends each 32-byte reply in two USB packets). They complete on the shared USB event thread. */
#define SER_NX 4
static UsbdXfer *g_serx[SER_NX];
static volatile int g_ser_pending;

static void ser_push(const uint8_t *b, int got)
{
    if (g_ser_trace) {
        char hex[64 * 3 + 1];
        hex[0] = 0;
        for (int i = 0; i < got && i < 64; i++)
            snprintf(hex + 3 * i, 4, "%02x ", b[i]);
        LOG("sinden rx: %d bytes: %s", got, hex);
    }
    pthread_mutex_lock(&g_ser.mu);
    for (int i = 0; i < got; i++) {
        if (g_ser.head - g_ser.tail >= SER_RING) {
            g_ser.overflow++;
            break;
        }
        g_ser.buf[g_ser.head++ % SER_RING] = b[i];
    }
    pthread_cond_broadcast(&g_ser.cv);
    pthread_mutex_unlock(&g_ser.mu);
}

static void ser_cb(void *tp)
{
    UsbdXfer *t = tp;
    static unsigned errors;
    if (t->status == 0 && t->actual_length > 0)
        ser_push(t->buffer, t->actual_length);
    if (t->status == 0) {
        errors = 0;
    } else {
        if (errors++ < 3)
            LOG("sinden: serial transfer status %d", t->status);
    }
    /* libusb: 5 = no device; give up after many errors in a row */
    if (!g_stop && t->status != 5 && errors < 50 && U.submit_transfer(t) == 0)
        return;
    if (__sync_sub_and_fetch(&g_ser_pending, 1) == 0) {
        pthread_mutex_lock(&g_ser.mu);
        g_ser.dead = 1;
        pthread_cond_broadcast(&g_ser.cv);
        pthread_mutex_unlock(&g_ser.mu);
    }
}

static int ser_start_reads(void)
{
    if (!U.alloc_transfer || !U.fill_bulk_transfer || !U.submit_transfer || usbd_events_start() != 0) {
        LOG("sinden: async USB calls missing");
        return -1;
    }
    int mps = g_if[g_data_if].ep_in_mps > 0 && g_if[g_data_if].ep_in_mps <= 64 ? g_if[g_data_if].ep_in_mps : 64;
    int ok = 0;
    for (int i = 0; i < SER_NX; i++) {
        if (!g_serx[i]) /* kept for the life of the process: a transfer may still be queued after a close */
            g_serx[i] = U.alloc_transfer(0);
        UsbdXfer *t = g_serx[i];
        static unsigned char bufs[SER_NX][64];
        if (!t)
            break;
        U.fill_bulk_transfer(t, g_h, (unsigned char)g_if[g_data_if].ep_in, bufs[i], mps, ser_cb, NULL, 0);
        if (t->endpoint != (unsigned char)g_if[g_data_if].ep_in || t->buffer != bufs[i] || t->length != mps) {
            LOG("sinden: transfer struct differs from libusb's; no async serial");
            break;
        }
        __sync_fetch_and_add(&g_ser_pending, 1);
        if (U.submit_transfer(t) != 0) {
            __sync_fetch_and_sub(&g_ser_pending, 1);
            break;
        }
        ok++;
    }
    LOG("sinden: %d of %d serial reads queued", ok, SER_NX);
    return ok ? 0 : -1;
}

static int ser_write(void *ctx, const uint8_t *b, int n)
{
    (void)ctx;
    int got = 0;
    int r = U.bulk_transfer(g_h, (unsigned char)g_if[g_data_if].ep_out, (unsigned char *)b, n, &got, CTRL_TIMEOUT);
    return r == 0 ? got : -1;
}

static int ser_read(void *ctx, uint8_t *b, int n, int timeout_ms)
{
    (void)ctx;
    uint64_t deadline = now_us() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0) * 1000;
    pthread_mutex_lock(&g_ser.mu);
    while (g_ser.head == g_ser.tail && !g_ser.dead && !g_stop) {
        uint64_t t = now_us();
        if (t >= deadline)
            break;
        pthread_mutex_unlock(&g_ser.mu);
        /* PS5 libc: no pthread_cond_timedwait clock guarantees here, poll in 1 ms steps */
        usleep(1000);
        pthread_mutex_lock(&g_ser.mu);
    }
    int k = 0;
    while (k < n && g_ser.tail != g_ser.head)
        b[k++] = g_ser.buf[g_ser.tail++ % SER_RING];
    int dead = g_ser.dead;
    pthread_mutex_unlock(&g_ser.mu);
    return k > 0 ? k : dead ? -1 : 0;
}

static unsigned ser_now(void *ctx)
{
    (void)ctx;
    return (unsigned)(now_us() / 1000);
}

static void ser_sleep(void *ctx, int ms)
{
    (void)ctx;
    usleep((useconds_t)ms * 1000);
}

/* Serial button report -> RL_B_*. Bit 0 of s1 is the trigger (sindenrs src/protocol/event.rs); the rest was
 * mapped on a blue Sinden with firmware 2.1, one press each: s1 02 reload, 04 left front, 08 right front,
 * 10 left back, 20 right back; s2 01 up, 02 down, 04 left, 08 right. Raw values also go to keys[6..7]. */
static void sinden_buttons(void *ctx, uint8_t s1, uint8_t s2, uint8_t extra)
{
    (void)ctx;
    /* trigger, reload -> THUMB, left front -> FRONT1 (pick/start), right front -> FRONT2 (hold: calibrate/back),
     * left back -> PALM, right back -> STICK */
    static const uint32_t m1[6] = {RL_B_TRIGGER, RL_B_THUMB, RL_B_FRONT1, RL_B_FRONT2, RL_B_PALM, RL_B_STICK};
    static const uint32_t m2[4] = {RL_B_UP, RL_B_DOWN, RL_B_LEFT, RL_B_RIGHT};
    uint32_t bits = 0;
    for (int i = 0; i < 6; i++)
        if (s1 & (1u << i))
            bits |= m1[i];
    for (int i = 0; i < 4; i++)
        if (s2 & (1u << i))
            bits |= m2[i];
    pthread_mutex_lock(&g_mu);
    g_serial_bits = bits;
    g_st.buttons = g_mouse_bits | g_key_bits | g_serial_bits;
    g_st.keys[6] = s1; /* raw, for the button test */
    g_st.keys[7] = s2;
    g_st.reports++;
    g_last_report_us = now_us();
    g_dirty = 1;
    pthread_mutex_unlock(&g_mu);
    LOG("sinden btn: s1 %02x s2 %02x (%02x) -> bits %04x", s1, s2, extra, (unsigned)bits);
}

static void sinden_other(void *ctx, uint8_t b)
{
    static unsigned logged;
    (void)ctx;
    if (b == 200 || b == 201 || b == 202)
        LOG("sinden: gun's own calibration mode %s", b == 200 ? "entered" : b == 201 ? "set" : "left");
    else if (logged++ < 20)
        LOG("sinden: serial byte %u", b);
}

static void *sinden_thread(void *arg)
{
    (void)arg;
    g_sinden_settled = 0;
    pthread_mutex_lock(&g_ser.mu);
    g_ser.head = g_ser.tail = 0;
    g_ser.overflow = 0;
    g_ser.dead = 0;
    pthread_mutex_unlock(&g_ser.mu);
    if (g_ser_pending > 0) {
        LOG("sinden: %d serial reads still queued from the last connection; not starting", g_ser_pending);
        g_sinden_settled = 1;
        return NULL;
    }
    if (ser_start_reads() != 0) {
        g_sinden_settled = 1;
        return NULL;
    }
    SgPort p = {ser_write, ser_read, ser_sleep, ser_now, NULL};
    uint8_t nonce[32];
    uint64_t seed = now_us() ^ ((uint64_t)(uintptr_t)&p << 16);
    for (int i = 0; i < 32; i++) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        nonce[i] = (uint8_t)(seed >> 56);
    }
    /* a plain query first (101, firmware version, ~1 ms): if the gun does not answer it is probably still
     * waiting for the 32 bytes of an auth step from an earlier attempt, which 32 bytes in one write release */
    uint8_t fw[2] = {0, 0};
    int q = sg_query(&p, 101, fw, 2, 300);
    if (q != 2) {
        LOG("sinden: no answer to the firmware query (%d bytes), releasing a waiting gun", q);
        sg_unwedge(&p);
        q = sg_query(&p, 101, fw, 2, 300);
    }
    LOG("sinden: firmware %d.%d (%d bytes)", fw[0], fw[1], q);
    {
        uint8_t want[32];
        sg_gun_response(nonce, want);
        char hex[32 * 2 + 1];
        for (int i = 0; i < 32; i++)
            snprintf(hex + 2 * i, 3, "%02x", want[i]);
        LOG("sinden: expected answer to our nonce: %s", hex);
    }
    g_ser_trace = 1;
    char why[96];
    int ms[3];
    /* firmware 2.1 answered nothing within 2 s on the first try on the console, so wait up to 10 s and log the times */
    int r = sg_handshake(&p, nonce, 6000, ms, why, sizeof(why));
    LOG("sinden: handshake: %s (answer %d ms, challenge %d ms, verdict %d ms)", why, ms[0], ms[1], ms[2]);
    if (r != 0 && !g_stop) {
        /* the gun may still wait for an auth payload from an earlier, interrupted session */
        LOG("sinden: sending 32 bytes to release a waiting gun, then trying again");
        sg_unwedge(&p);
        /* a fresh nonce: an answer to the old one arriving late must not pass for the new one */
        for (int i = 0; i < 32; i++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            nonce[i] = (uint8_t)(seed >> 56);
        }
        r = sg_handshake(&p, nonce, 6000, ms, why, sizeof(why));
        LOG("sinden: handshake (2nd try): %s (answer %d ms, challenge %d ms, verdict %d ms)", why, ms[0], ms[1],
            ms[2]);
    }
    g_ser_trace = 0;
    g_sinden_settled = 1;
    if (r != 0) {
        notify("Sinden: no handshake, no buttons (see reaperd.log)");
        return NULL;
    }
    r = sg_start(&p);
    LOG("sinden: button reports on, streaming started = %d", r);
    if (r == 0)
        notify("Sinden ready");
    SgParser ps = {{0}, 0};
    uint64_t last_pos = 0;
    int errors = 0;
    while (!g_stop) {
        uint8_t b[64];
        int n = ser_read(NULL, b, sizeof(b), 8);
        if (n > 0) {
            errors = 0;
            sg_feed(&ps, b, n, sinden_buttons, sinden_other, NULL);
        } else if (n < 0) {
            if (errors++ == 0)
                LOG("sinden: serial read error");
            if (errors > 200) {
                LOG("sinden: serial gone");
                break;
            }
            usleep(5000);
        }
        /* the aim back to the gun, like the vendor driver: it drives the gun's own mouse output */
        uint64_t t = now_us();
        if (t - last_pos >= 16000) {
            last_pos = t;
            pthread_mutex_lock(&g_mu);
            int x = g_st.x, y = g_st.y, track = (g_st.flags & RL_F_TRACK) != 0;
            pthread_mutex_unlock(&g_mu);
            if (track) {
                uint8_t f[7];
                sg_position(x, y, f);
                ser_write(NULL, f, 7);
            }
        }
    }
    return NULL;
}

/* ------------------------------------------------------------ open/close */

static void claim(Iface *f)
{
    if (U.kernel_driver_active && U.detach_kernel_driver) {
        int a = U.kernel_driver_active(g_h, f->num);
        if (a == 1) {
            int r = U.detach_kernel_driver(g_h, f->num);
            f->detached = r == 0;
            LOG("if%d: system driver attached, detach = 0x%08x", f->num, (unsigned)r);
        } else if (g_cfg.probe) {
            LOG("if%d: kernel_driver_active = 0x%08x", f->num, (unsigned)a);
        }
    }
    int r = U.claim_interface(g_h, f->num);
    f->claimed = r == 0;
    LOG("if%d: claim = 0x%08x", f->num, (unsigned)r);
}

static void setup_hid(Iface *f)
{
    static uint8_t rdesc[1024];
    int want = f->rdesc_len > 0 && f->rdesc_len <= (int)sizeof(rdesc) ? f->rdesc_len : (int)sizeof(rdesc);
    int r = U.control_transfer(g_h, 0x81, 6, 0x2200, (uint16_t)f->num, rdesc, (uint16_t)want, CTRL_TIMEOUT);
    if (r > 0) {
        char pre[24];
        snprintf(pre, sizeof(pre), "if%d rdesc ", f->num);
        LOG("if%d: report descriptor, %d bytes", f->num, r);
        log_hex(pre, rdesc, (size_t)r);
        f->desc_ok = hid_parse(rdesc, (size_t)r, &f->desc) == 0;
        LOG("if%d: parse %s, %d fields%s%s", f->num, f->desc_ok ? "ok" : "FAILED", f->desc.nfields,
            f->desc.has_ids ? ", report IDs" : "", f->desc.truncated ? ", TRUNCATED" : "");
        for (int i = 0; i < f->desc.nfields && (g_cfg.probe || i < 12); i++) {
            char s[160];
            hid_field_str(&f->desc.field[i], s, sizeof(s));
            LOG("if%d:   %s", f->num, s);
        }
        for (int id = 0; id < 256; id++) {
            if (f->desc.in_bits[id] || f->desc.out_bits[id] || f->desc.feat_bits[id])
                LOG("if%d:   report id %d: in %u bits, out %u bits, feature %u bits", f->num, id,
                    f->desc.in_bits[id], f->desc.out_bits[id], f->desc.feat_bits[id]);
        }
    } else {
        LOG("if%d: GET_DESCRIPTOR(report) = 0x%08x", f->num, (unsigned)r);
    }
    if (f->sub == 1) { /* boot interface: ask for report protocol (absolute reports) */
        uint8_t proto = 0xFF;
        int g = U.control_transfer(g_h, 0xA1, 0x03, 0, (uint16_t)f->num, &proto, 1, CTRL_TIMEOUT);
        int s = U.control_transfer(g_h, 0x21, 0x0B, 1, (uint16_t)f->num, NULL, 0, CTRL_TIMEOUT);
        LOG("if%d: GET_PROTOCOL = %d (%s), SET_PROTOCOL(report) = 0x%08x", f->num, g,
            g == 1 ? (proto ? "report" : "boot") : "?", (unsigned)s);
    }
    r = U.control_transfer(g_h, 0x21, 0x0A, 0, (uint16_t)f->num, NULL, 0, CTRL_TIMEOUT);
    if (g_cfg.probe)
        LOG("if%d: SET_IDLE(0) = 0x%08x", f->num, (unsigned)r);
}

static void setup_serial(void)
{
    if (g_data_if < 0)
        return;
    claim(&g_if[g_data_if]);
    if (g_comm_if >= 0) {
        uint8_t lc[7] = {0x00, 0xC2, 0x01, 0x00, 0, 0, 8}; /* 115200 8N1 */
        int a = U.control_transfer(g_h, 0x21, 0x20, 0, (uint16_t)g_comm_if, lc, 7, CTRL_TIMEOUT);
        int b = U.control_transfer(g_h, 0x21, 0x22, 3, (uint16_t)g_comm_if, NULL, 0, CTRL_TIMEOUT);
        LOG("serial: if%d SET_LINE_CODING = 0x%08x, SET_CONTROL_LINE_STATE(DTR|RTS) = 0x%08x", g_comm_if,
            (unsigned)a, (unsigned)b);
    }
    if (g_if[g_data_if].claimed)
        g_st.flags |= RL_F_SERIAL;
}

static int open_gun(usbd_device *dev, const usbd_device_descriptor *dd, const char *prod, int sinden)
{
    g_sinden = sinden;
    if (U.open(dev, &g_h) != 0 || !g_h) {
        g_h = NULL;
        return 0;
    }
    static uint8_t cfg[1024];
    int r = U.control_transfer(g_h, 0x80, 6, 0x0200, 0, cfg, 9, CTRL_TIMEOUT);
    int total = r >= 4 ? (cfg[2] | cfg[3] << 8) : 0;
    if (total > (int)sizeof(cfg))
        total = sizeof(cfg);
    r = total > 0 ? U.control_transfer(g_h, 0x80, 6, 0x0200, 0, cfg, (uint16_t)total, CTRL_TIMEOUT) : r;
    if (r <= 0) {
        LOG("gun: GET_DESCRIPTOR(config) = 0x%08x", (unsigned)r);
        U.close(g_h);
        g_h = NULL;
        return 0;
    }
    LOG("gun: configuration descriptor, %d bytes", r);
    log_hex("cfg ", cfg, (size_t)r);
    parse_config(cfg, r);
    for (int i = 0; i < g_nif; i++) {
        Iface *f = &g_if[i];
        LOG("gun: if%d class %02x/%02x/%02x in 0x%02x %s %d, out 0x%02x %s %d, report desc %d", f->num, f->cls,
            f->sub, f->proto, f->ep_in, type_name(f->ep_in_type), f->ep_in_mps, f->ep_out,
            type_name(f->ep_out_type), f->ep_out_mps, f->rdesc_len);
    }

    memset(&g_st, 0, sizeof(g_st));
    g_st.magic = RL_STATE_MAGIC;
    g_st.vid = dd->idVendor;
    g_st.pid = dd->idProduct;
    const char *p = strstr(prod, "Shooter ");
    if (!p)
        p = strstr(prod, "shooter ");
    if (p && p[8] >= '1' && p[8] <= '4')
        g_st.player = (uint8_t)(p[8] - '0');
    if (g_sinden) {
        g_st.player = dd->idProduct == 0x0f39 ? 2 : 1;
        g_st.flags |= RL_F_SINDEN;
        g_st.x_min = g_st.y_min = 0;
        g_st.x_max = g_st.y_max = 32767;
    }
    g_mouse_bits = g_key_bits = g_serial_bits = 0;
    g_stop = g_lost = 0;

    for (int i = 0; i < g_nif; i++) {
        Iface *f = &g_if[i];
        if (f->cls != 3)
            continue;
        claim(f);
        if (f->claimed)
            setup_hid(f);
    }
    setup_serial(); /* Sinden: buttons only arrive over serial after the handshake (sinden_thread) */
    for (int i = 0; i < g_nif; i++) {
        Iface *f = &g_if[i];
        if (f->cls == 3 && f->claimed && f->ep_in && f->ep_in_type == 3 && f->desc_ok)
            g_st.flags |= RL_F_GUN;
        if (f->cls == 3 && f->claimed && (f->ep_out || f->desc.out_bits[0xAA] || f->desc.out_bits[0]))
            g_st.flags |= RL_F_CAL_OUT;
    }
    if (!(g_st.flags & RL_F_GUN)) {
        LOG("gun: no usable HID input interface");
        gun_close("unusable");
        return 0;
    }
    for (int i = 0; i < g_nif; i++) {
        Iface *f = &g_if[i];
        if (f->cls == 3 && f->claimed && f->ep_in && f->ep_in_type == 3)
            f->thread_on = pthread_create(&f->thread, NULL, reader, f) == 0;
    }
    if (g_sinden && g_data_if >= 0 && g_if[g_data_if].claimed)
        g_sthread_on = pthread_create(&g_sthread, NULL, sinden_thread, NULL) == 0;
    else if (g_sinden) {
        LOG("sinden: serial interface not claimed, no buttons");
        g_sinden_settled = 1;
    }
    g_last_report_us = now_us();
    g_dirty = 1;
    char msg[96];
    snprintf(msg, sizeof(msg), "%s connected (%04x:%04x, player %d)", g_sinden ? "Sinden" : "Reaper", g_st.vid,
             g_st.pid, g_st.player);
    LOG("gun: %s", msg);
    notify(msg);
    return 1;
}

void gun_init(const GunConfig *cfg)
{
    g_cfg = *cfg;
}

int gun_is_open(void)
{
    return g_h != NULL;
}

int gun_lost(void)
{
    return g_lost;
}

int gun_scan(void)
{
    if (g_h)
        return 1;
    usbd_device **list = NULL;
    long n = U.get_device_list(&list);
    if (n < 0 || !list) {
        LOG("scan: sceUsbdGetDeviceList = %ld", n);
        return 0;
    }
    if (n != g_seen_count) { /* something was plugged or unplugged */
        g_nseen = 0;
        g_seen_count = n;
    }
    int log_all = g_cfg.probe && !g_logged_list;
    if (log_all)
        LOG("scan: %ld USB devices", n);
    int opened = 0;
    for (long i = 0; i < n && !opened; i++) {
        usbd_device_descriptor dd;
        memset(&dd, 0, sizeof(dd));
        if (U.get_device_descriptor(list[i], &dd) != 0)
            continue;
        int bus = U.get_bus_number ? U.get_bus_number(list[i]) : -1;
        int addr = U.get_device_address ? U.get_device_address(list[i]) : -1;
        int id_match = g_cfg.vid && dd.idVendor == g_cfg.vid && dd.idProduct == g_cfg.pid;
        if (!log_all && !id_match && seen_before(dd.idVendor, dd.idProduct, bus, addr))
            continue;
        char man[64] = "", prod[64] = "";
        usbd_handle *h = NULL;
        if (log_all || id_match || dd.iProduct) {
            /* Names need an open handle; opening does not take the device from its driver. */
            if (U.open(list[i], &h) == 0 && h) {
                get_string(h, dd.iManufacturer, man, sizeof(man));
                get_string(h, dd.iProduct, prod, sizeof(prod));
                U.close(h);
            }
        }
        int name_match = ci_contains(prod, "retro shooter") || ci_contains(man, "3agame");
        int sinden = is_sinden_gun(dd.idVendor, dd.idProduct);
        if (log_all)
            LOG("scan:   bus %d addr %d  %04x:%04x class %02x  \"%s\" \"%s\"%s", bus, addr, dd.idVendor,
                dd.idProduct, dd.bDeviceClass, man, prod,
                sinden ? "  <- Sinden" : (name_match || id_match) ? "  <- Reaper" : "");
        if (name_match || id_match || sinden)
            opened = open_gun(list[i], &dd, prod, sinden);
        else if (g_nseen < SEEN_MAX && !seen_before(dd.idVendor, dd.idProduct, bus, addr)) {
            g_seen[g_nseen].vid = dd.idVendor;
            g_seen[g_nseen].pid = dd.idProduct;
            g_seen[g_nseen].bus = bus;
            g_seen[g_nseen].addr = addr;
            g_nseen++;
        }
    }
    if (log_all)
        g_logged_list = 1;
    U.free_device_list(list, 1);
    return opened;
}

void gun_close(const char *why)
{
    if (!g_h)
        return;
    g_stop = 1;
    for (int i = 0; i < g_nif; i++)
        if (g_if[i].thread_on) {
            pthread_join(g_if[i].thread, NULL);
            g_if[i].thread_on = 0;
        }
    if (g_sthread_on) {
        pthread_join(g_sthread, NULL);
        g_sthread_on = 0;
    }
    /* queued serial reads finish when the gun is gone; on a plain exit they stay queued (never cancelled:
     * cancelling crashed libSceUsbd for the camera), so the serial interface and the handle stay open */
    int ser_busy = g_ser_pending > 0;
    if (ser_busy)
        LOG("sinden: %d serial reads still queued, leaving the serial interface and handle open", g_ser_pending);
    for (int i = 0; i < g_nif; i++) {
        Iface *f = &g_if[i];
        if (f->claimed && U.release_interface && !(ser_busy && f == &g_if[g_data_if]))
            U.release_interface(g_h, f->num);
        if (f->detached && U.attach_kernel_driver) {
            int r = U.attach_kernel_driver(g_h, f->num);
            LOG("if%d: give back to the system driver = 0x%08x", f->num, (unsigned)r);
        }
        f->claimed = f->detached = 0;
    }
    if (!ser_busy)
        U.close(g_h);
    g_h = NULL;
    pthread_mutex_lock(&g_mu);
    g_st.flags = 0;
    g_st.buttons = 0;
    g_dirty = 1;
    pthread_mutex_unlock(&g_mu);
    g_logged_list = 0;
    LOG("gun: closed (%s)", why);
    notify(g_sinden ? "Sinden disconnected" : "Reaper disconnected");
    g_sinden = 0;
}

int gun_sinden_settled(void)
{
    return g_sinden_settled;
}

int gun_is_sinden(void)
{
    return g_h != NULL && g_sinden;
}

void gun_set_camera(int on)
{
    pthread_mutex_lock(&g_mu);
    if (on)
        g_st.flags |= RL_F_CAMERA;
    else
        g_st.flags &= ~(RL_F_CAMERA | RL_F_TRACK);
    g_dirty = 1;
    pthread_mutex_unlock(&g_mu);
}

/* Aim from the Sinden tracker, one call per camera frame. x/y: 0..32767 across the screen's outer edge; values
 * beyond that range are kept (off screen). Without a border the last aim stays and RL_F_TRACK is cleared. */
void gun_set_aim(const SvResult *r)
{
    pthread_mutex_lock(&g_mu);
    if (!g_sinden) {
        pthread_mutex_unlock(&g_mu);
        return;
    }
    if (r->ok) {
        float x = r->aim_x * 32767.0f, y = r->aim_y * 32767.0f;
        g_st.x = (int32_t)lrintf(x < -100000.0f ? -100000.0f : x > 100000.0f ? 100000.0f : x);
        g_st.y = (int32_t)lrintf(y < -100000.0f ? -100000.0f : y > 100000.0f ? 100000.0f : y);
        g_st.flags |= RL_F_ABS | RL_F_TRACK;
        if (r->aim_x < 0 || r->aim_x > 1 || r->aim_y < 0 || r->aim_y > 1)
            g_st.flags |= RL_F_OFFSCREEN;
        else
            g_st.flags &= ~RL_F_OFFSCREEN;
    } else {
        g_st.flags &= ~RL_F_TRACK;
        if (r->off_screen)
            g_st.flags |= RL_F_OFFSCREEN;
    }
    g_dirty = 1;
    pthread_mutex_unlock(&g_mu);
}

/* Result of a Sinden calibration command, echoed to the title. */
void gun_set_cal_result(uint8_t seq, int result)
{
    pthread_mutex_lock(&g_mu);
    g_st.cal_step = seq;
    g_st.cal_result = (int16_t)result;
    g_dirty = 1;
    pthread_mutex_unlock(&g_mu);
}

int gun_snapshot(RlState *out)
{
    pthread_mutex_lock(&g_mu);
    int d = g_dirty;
    g_dirty = 0;
    g_st.magic = RL_STATE_MAGIC;
    g_st.age_us = g_h ? now_us() - g_last_report_us : 0;
    *out = g_st;
    pthread_mutex_unlock(&g_mu);
    return d;
}

/* What a Linux hidraw write of {0xAA, step} becomes (drivers/hid/usbhid/hid-core.c):
 * the interrupt OUT endpoint if the interface has one, else SET_REPORT(Output, id 0xAA). */
int gun_cal(uint8_t step)
{
    if (!g_h)
        return -1;
    uint8_t buf[2] = {0xAA, step};
    int r = -1;
    Iface *pick = NULL;
    for (int i = 0; i < g_nif && !pick; i++)
        if (g_if[i].cls == 3 && g_if[i].claimed && g_if[i].ep_out && g_if[i].ep_out_type == 3)
            pick = &g_if[i];
    if (pick) {
        int got = 0;
        r = U.interrupt_transfer(g_h, (unsigned char)pick->ep_out, buf, 2, &got, CTRL_TIMEOUT);
        LOG("cal: AA %02X -> if%d interrupt OUT 0x%02x = 0x%08x (%d bytes)", step, pick->num, pick->ep_out,
            (unsigned)r, got);
    } else {
        for (int i = 0; i < g_nif && !pick; i++)
            if (g_if[i].cls == 3 && g_if[i].claimed && g_if[i].desc.out_bits[0xAA])
                pick = &g_if[i];
        for (int i = 0; i < g_nif && !pick; i++)
            if (g_if[i].cls == 3 && g_if[i].claimed && (g_if[i].desc.has_ids || g_if[i].desc.out_bits[0]))
                pick = &g_if[i];
        for (int i = 0; i < g_nif && !pick; i++)
            if (g_if[i].cls == 3 && g_if[i].claimed)
                pick = &g_if[i];
        if (pick) {
            r = U.control_transfer(g_h, 0x21, 0x09, 0x02AA, (uint16_t)pick->num, buf, 2, CTRL_TIMEOUT);
            LOG("cal: AA %02X -> if%d SET_REPORT(output, id 0xAA) = 0x%08x", step, pick->num, (unsigned)r);
        }
    }
    pthread_mutex_lock(&g_mu);
    g_st.cal_step = step;
    g_st.cal_result = (int16_t)(r < 0 ? -1 : r);
    g_dirty = 1;
    pthread_mutex_unlock(&g_mu);
    return r;
}

int gun_serial(const uint8_t *data, int len)
{
    if (!g_h || g_data_if < 0 || !g_if[g_data_if].claimed)
        return -1;
    int got = 0;
    int r = U.bulk_transfer(g_h, (unsigned char)g_if[g_data_if].ep_out, (unsigned char *)data, len, &got,
                            CTRL_TIMEOUT);
    LOG("serial: \"%.*s\" -> 0x%08x (%d bytes)", len, (const char *)data, (unsigned)r, got);
    return r;
}
