/*
 * ps5-lightgun - Sinden camera in the bridge (see sinden_cam.h).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Everything here was measured on the console first with bridge/sindencam.c (docs/sinden.md): alt 1 is the only iso setting the PS5 kernel can allocate; set alt 0 before probe/commit;
 * manual exposure 1.8 ms; never cancel + SetInterfaceAltSetting after real transfers (crash in libSceUsbd).
 * The transfer struct is libusb's public struct libusb_transfer (checked at run time after Fill).
 * UVC: USB Video Class 1.1, 4.3.1.1 (probe/commit), 2.4.3.3 (payload header), 4.2.2 (controls).
 * Camera ids from sindenrs (https://github.com/schlarpc/sindenrs @ 9c287a7, MIT, src/ids.rs) plus 16d0:1098
 * seen on a blue Sinden (16c0:0f39).
 */
#include "sinden_cam.h"

#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "log.h"
#include "usbd.h"

#define VS_IF 1
#define VS_EP 0x81
#define ALT 1
#define PKT 1020
#define NXFER 8
#define NPKT 8
#define FRAME_MAX (640 * 480 * 2)
#define EXPOSURE 18 /* 100 us units */
#define CAL_MAX 8
#define CONF REAPERD_DIR "/sinden.conf"

static const uint16_t cam_ids[][2] = {{0x16d0, 0x1098}, {0x32e4, 0x9210}, {0x05a3, 0x9210}, {0x16d0, 0x0109}};

typedef struct {
    unsigned int length, actual_length;
    int status;
} IsoDesc;

typedef struct Xfer Xfer;
typedef void (*xfer_cb)(Xfer *);
struct Xfer {
    usbd_handle *dev_handle;
    uint8_t flags;
    unsigned char endpoint, type;
    unsigned int timeout;
    int status, length, actual_length;
    xfer_cb callback;
    void *user_data;
    unsigned char *buffer;
    int num_iso_packets;
    IsoDesc iso[];
};

static struct {
    Xfer *(*alloc)(int);
    int (*submit)(Xfer *);
    void (*fill_iso)(Xfer *, usbd_handle *, unsigned char, unsigned char *, int, int, xfer_cb, void *, unsigned);
    void (*set_iso_lengths)(Xfer *, unsigned);
    int (*handle_events)(void *ctx);
    int (*set_alt)(usbd_handle *, int, int);
} A;
static int g_resolved;

static scam_aim_fn g_on_aim;
static usbd_handle *g_h;
static volatile int g_open, g_stop, g_lost, g_inflight;
static pthread_t g_vt;
static int g_vt_on;

/* frame assembly (event thread only) */
static uint8_t *g_frame;
static size_t g_flen;
static int g_fid = -1, g_bad;
static unsigned g_err_streak;

/* hand-off to the tracker thread */
static uint8_t *g_vbuf;
static size_t g_vlen;
static volatile int g_vfull;

/* tracker state, statistics and calibration */
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static SvConfig g_cfg;
static SvResult g_last_ok;
static uint64_t g_last_ok_us;
static struct {
    unsigned frames, ok, off, dropped, xfer_err;
    unsigned dec_sum, find_sum, dec_max;
    const char *why;
    uint64_t since;
} g_stat;
static float g_cal_dx[CAL_MAX], g_cal_dy[CAL_MAX];
static int g_cal_n;

/* ------------------------------------------------------------ configuration file */

static void load_conf(void)
{
    FILE *f = fopen(CONF, "r");
    if (!f) {
        LOG("sinden: no %s, aiming with the camera axis until calibrated", CONF);
        return;
    }
    char line[96];
    float v;
    int n;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "aim_dx=%f", &v) == 1)
            g_cfg.aim_dx = v;
        else if (sscanf(line, "aim_dy=%f", &v) == 1)
            g_cfg.aim_dy = v;
        else if (sscanf(line, "k1=%f", &v) == 1)
            g_cfg.k1 = v;
        else if (sscanf(line, "flip=%d", &n) == 1)
            g_cfg.flip = n != 0;
    }
    fclose(f);
    LOG("sinden: %s: aim offset %.1f %.1f px, k1 %.3f, flip %d", CONF, g_cfg.aim_dx, g_cfg.aim_dy, g_cfg.k1,
        g_cfg.flip);
}

static int save_conf(void)
{
    FILE *f = fopen(CONF, "w");
    if (!f)
        return -1;
    fprintf(f, "# Sinden calibration, written by reaperd (Reaper Range: CALIBRATE GUN)\n");
    fprintf(f, "aim_dx=%.2f\naim_dy=%.2f\nk1=%.3f\nflip=%d\n", g_cfg.aim_dx, g_cfg.aim_dy, g_cfg.k1, g_cfg.flip);
    fclose(f);
    return 0;
}

/* ------------------------------------------------------------ USB */

static int resolve(void)
{
    if (g_resolved)
        return 0;
    void *m = dlopen("libSceUsbd.sprx", RTLD_LAZY);
    if (!m)
        m = dlopen("/system/common/lib/libSceUsbd.sprx", RTLD_LAZY);
    if (!m)
        return -1;
    *(void **)&A.alloc = dlsym(m, "sceUsbdAllocTransfer");
    *(void **)&A.submit = dlsym(m, "sceUsbdSubmitTransfer");
    *(void **)&A.fill_iso = dlsym(m, "sceUsbdFillIsoTransfer");
    *(void **)&A.set_iso_lengths = dlsym(m, "sceUsbdSetIsoPacketLengths");
    *(void **)&A.handle_events = dlsym(m, "sceUsbdHandleEvents");
    *(void **)&A.set_alt = dlsym(m, "sceUsbdSetInterfaceAltSetting");
    if (!A.alloc || !A.submit || !A.fill_iso || !A.set_iso_lengths || !A.handle_events || !A.set_alt) {
        LOG("sinden: libSceUsbd async/iso calls missing");
        return -1;
    }
    g_resolved = 1;
    return 0;
}

static int ctrl(uint8_t rt, uint8_t req, uint16_t val, uint16_t idx, uint8_t *d, uint16_t len)
{
    return U.control_transfer(g_h, rt, req, val, idx, d, len, 1000);
}

static void frame_done(void)
{
    if (g_flen > 4 && !g_bad && g_frame[0] == 0xFF && g_frame[1] == 0xD8) {
        if (!g_vfull) {
            memcpy(g_vbuf, g_frame, g_flen);
            g_vlen = g_flen;
            __sync_synchronize();
            g_vfull = 1;
        } else
            g_stat.dropped++;
    }
    g_flen = 0;
    g_bad = 0;
}

static void on_xfer(Xfer *t)
{
    if (t->status == 0) {
        g_err_streak = 0;
        for (int i = 0; i < t->num_iso_packets; i++) {
            IsoDesc *d = &t->iso[i];
            if (d->status != 0 || d->actual_length == 0)
                continue;
            const uint8_t *p = t->buffer + (size_t)i * PKT;
            unsigned hl = p[0];
            if (hl < 2 || hl > d->actual_length)
                continue;
            uint8_t bfh = p[1];
            int fid = bfh & 1;
            if (g_fid >= 0 && fid != g_fid)
                frame_done();
            g_fid = fid;
            if (bfh & 0x40)
                g_bad = 1;
            size_t n = d->actual_length - hl;
            if (g_flen + n <= FRAME_MAX)
                memcpy(g_frame + g_flen, p + hl, n);
            else
                g_bad = 1;
            g_flen += n;
            if (bfh & 0x02)
                frame_done();
        }
    } else if (t->status != 3) {
        g_stat.xfer_err++;
        /* libusb: 5 = no device; a long run of errors means the camera is gone too */
        if (t->status == 5 || ++g_err_streak > 200)
            g_lost = 1;
    }
    if (!g_stop && !g_lost) {
        if (A.submit(t) == 0)
            return;
        g_lost = 1; /* a transfer that cannot be resubmitted: the camera is gone (seen after a replug) */
    }
    __sync_fetch_and_sub(&g_inflight, 1);
}

static void *vision_thread(void *arg)
{
    (void)arg;
    while (g_open && !g_stop) {
        if (!g_vfull) {
            usleep(1000);
            continue;
        }
        SvConfig cfg;
        pthread_mutex_lock(&g_mu);
        cfg = g_cfg;
        pthread_mutex_unlock(&g_mu);
        SvResult r;
        sv_process_jpeg(&cfg, g_vbuf, g_vlen, &r, NULL);
        __sync_synchronize();
        g_vfull = 0;
        pthread_mutex_lock(&g_mu);
        g_stat.frames++;
        g_stat.dec_sum += r.decode_us;
        g_stat.find_sum += r.find_us;
        if (r.decode_us > g_stat.dec_max)
            g_stat.dec_max = r.decode_us;
        if (r.ok) {
            g_stat.ok++;
            g_last_ok = r;
            g_last_ok_us = now_us();
        } else {
            g_stat.off += r.off_screen;
            g_stat.why = r.why;
        }
        pthread_mutex_unlock(&g_mu);
        if (g_on_aim)
            g_on_aim(&r);
    }
    return NULL;
}

static int is_camera(uint16_t vid, uint16_t pid)
{
    for (size_t i = 0; i < sizeof(cam_ids) / sizeof(cam_ids[0]); i++)
        if (cam_ids[i][0] == vid && cam_ids[i][1] == pid)
            return 1;
    return 0;
}

static int start_stream(void)
{
    LOG("sinden: camera alt 0 = 0x%08x", (unsigned)A.set_alt(g_h, VS_IF, 0));
    uint8_t manual = 1;
    int r1 = ctrl(0x21, 0x01, 0x02 << 8, 1 << 8, &manual, 1);
    uint8_t ev[4] = {EXPOSURE & 0xFF, EXPOSURE >> 8, 0, 0};
    int r2 = ctrl(0x21, 0x01, 0x04 << 8, 1 << 8, ev, 4);
    LOG("sinden: manual exposure %d.%d ms = %d / %d", EXPOSURE / 10, EXPOSURE % 10, r1, r2);

    uint8_t lenb[2] = {0, 0};
    int r = ctrl(0xA1, 0x85, 0x0100, VS_IF, lenb, 2);
    int plen = r == 2 ? (lenb[0] | lenb[1] << 8) : 26;
    if (plen < 26 || plen > 48)
        plen = 26;
    uint8_t pr[48];
    memset(pr, 0, sizeof(pr));
    pr[0] = 1; /* bmHint: keep the frame interval */
    pr[2] = 1; /* MJPEG */
    pr[3] = 1; /* 640x480 */
    const unsigned interval = 166666;
    memcpy(pr + 4, &interval, 4);
    ctrl(0x21, 0x01, 0x0100, VS_IF, pr, (uint16_t)plen);
    ctrl(0xA1, 0x81, 0x0100, VS_IF, pr, (uint16_t)plen);
    r = ctrl(0x21, 0x01, 0x0200, VS_IF, pr, (uint16_t)plen);
    LOG("sinden: UVC format %d frame %d committed = %d", pr[2], pr[3], r);
    if (r < 0)
        return -1;
    r = A.set_alt(g_h, VS_IF, ALT);
    LOG("sinden: camera alt %d = 0x%08x", ALT, (unsigned)r);
    if (r != 0)
        return -1;

    if (usbd_events_start() != 0) { /* one event thread for the whole process, shared with gun.c */
        LOG("sinden: no USB event thread");
        return -1;
    }
    int ok = 0;
    for (int i = 0; i < NXFER; i++) {
        Xfer *x = A.alloc(NPKT);
        unsigned char *buf = malloc((size_t)PKT * NPKT);
        if (!x || !buf)
            break;
        A.fill_iso(x, g_h, VS_EP, buf, PKT * NPKT, NPKT, on_xfer, NULL, 0);
        A.set_iso_lengths(x, PKT);
        if (x->endpoint != VS_EP || x->type != 1 || x->num_iso_packets != NPKT || x->buffer != buf ||
            x->iso[0].length != PKT) {
            LOG("sinden: transfer struct differs from libusb's; not streaming");
            break;
        }
        __sync_fetch_and_add(&g_inflight, 1);
        if (A.submit(x) != 0) {
            __sync_fetch_and_sub(&g_inflight, 1);
            break;
        }
        ok++;
    }
    LOG("sinden: %d of %d iso transfers running", ok, NXFER);
    return ok ? 0 : -1;
}

/* ------------------------------------------------------------ API */

void scam_init(scam_aim_fn on_aim)
{
    g_on_aim = on_aim;
    sv_default_config(&g_cfg);
}

int scam_is_open(void)
{
    return g_open;
}

int scam_lost(void)
{
    return g_open && g_lost;
}

int scam_scan(void)
{
    static unsigned fails, calls;
    if (g_open)
        return 1;
    /* after three failed starts, try only every 30th call (each attempt leaves a handle open, see scam_close) */
    if (fails >= 3 && (++calls % 30) != 0)
        return 0;
    if (resolve() != 0)
        return 0;
    usbd_device **list = NULL;
    long n = U.get_device_list(&list);
    if (n < 0 || !list)
        return 0;
    usbd_device *dev = NULL;
    usbd_device_descriptor dd;
    for (long i = 0; i < n && !dev; i++) {
        memset(&dd, 0, sizeof(dd));
        if (U.get_device_descriptor(list[i], &dd) == 0 && is_camera(dd.idVendor, dd.idProduct))
            dev = list[i];
    }
    int opened = 0;
    if (dev && U.open(dev, &g_h) == 0 && g_h) {
        LOG("sinden: camera %04x:%04x found", dd.idVendor, dd.idProduct);
        int k = U.kernel_driver_active ? U.kernel_driver_active(g_h, VS_IF) : 0;
        if (k == 1 && U.detach_kernel_driver)
            LOG("sinden: camera if%d system driver detach = 0x%08x", VS_IF,
                (unsigned)U.detach_kernel_driver(g_h, VS_IF));
        int r = U.claim_interface(g_h, VS_IF);
        LOG("sinden: camera if%d claim = 0x%08x", VS_IF, (unsigned)r);
        if (!g_frame)
            g_frame = malloc(FRAME_MAX);
        if (!g_vbuf)
            g_vbuf = malloc(FRAME_MAX);
        pthread_mutex_lock(&g_mu);
        sv_default_config(&g_cfg);
        load_conf();
        memset(&g_stat, 0, sizeof(g_stat));
        g_stat.since = now_us();
        g_last_ok_us = 0;
        pthread_mutex_unlock(&g_mu);
        g_flen = 0;
        g_fid = -1;
        g_vfull = 0;
        g_err_streak = 0;
        g_stop = g_lost = 0;
        if (r == 0 && g_frame && g_vbuf && start_stream() == 0) {
            g_open = 1;
            g_vt_on = pthread_create(&g_vt, NULL, vision_thread, NULL) == 0;
            opened = 1;
            notify("Sinden camera streaming");
        } else {
            LOG("sinden: camera did not start");
            fails++;
            /* no Release/Close: transfers may have been submitted (see scam_close) */
            g_stop = 1;
        }
    }
    U.free_device_list(list, 1);
    return opened;
}

void scam_close(const char *why)
{
    if (!g_open)
        return;
    g_stop = 1;
    for (int w = 0; w < 30 && g_inflight > 0; w++)
        usleep(10000);
    g_open = 0;
    if (g_vt_on) {
        pthread_join(g_vt, NULL);
        g_vt_on = 0;
    }
    /* The handle is left open on purpose: Release/Close/SetInterfaceAltSetting after streaming are what
     * crashed inside libSceUsbd. A camera that comes back is a new device and gets a new handle. */
    g_h = NULL;
    g_inflight = 0;
    LOG("sinden: camera closed (%s)", why);
}

int scam_cal(uint8_t step, float u, float v)
{
    if (!g_open)
        return -3;
    pthread_mutex_lock(&g_mu);
    int r = 0;
    if (step == 0) {
        g_cal_n = 0;
        LOG("sinden cal: start");
    } else if (step == 0xFE) {
        g_cal_n = 0;
        LOG("sinden cal: cancelled");
    } else if (step == 0xFF) {
        if (g_cal_n < 2) {
            r = -2;
        } else {
            /* median of the samples on each axis: one shaky shot does not drag the result */
            float xs[CAL_MAX], ys[CAL_MAX];
            memcpy(xs, g_cal_dx, sizeof(float) * (size_t)g_cal_n);
            memcpy(ys, g_cal_dy, sizeof(float) * (size_t)g_cal_n);
            for (int i = 1; i < g_cal_n; i++)
                for (int j = i; j > 0 && xs[j] < xs[j - 1]; j--) {
                    float t = xs[j];
                    xs[j] = xs[j - 1];
                    xs[j - 1] = t;
                }
            for (int i = 1; i < g_cal_n; i++)
                for (int j = i; j > 0 && ys[j] < ys[j - 1]; j--) {
                    float t = ys[j];
                    ys[j] = ys[j - 1];
                    ys[j - 1] = t;
                }
            int m = g_cal_n / 2;
            g_cfg.aim_dx = g_cal_n % 2 ? xs[m] : 0.5f * (xs[m - 1] + xs[m]);
            g_cfg.aim_dy = g_cal_n % 2 ? ys[m] : 0.5f * (ys[m - 1] + ys[m]);
            r = save_conf();
            LOG("sinden cal: saved aim offset %.1f %.1f px from %d shots (%s)", g_cfg.aim_dx, g_cfg.aim_dy, g_cal_n,
                r == 0 ? CONF : "write FAILED");
        }
    } else if (step >= 1 && step <= CAL_MAX) {
        uint64_t age = g_last_ok_us ? now_us() - g_last_ok_us : ~0ull;
        float x = 0, y = 0;
        if (age > 150000 || !sv_screen_to_image(g_last_ok.corner, u, v, &x, &y)) {
            r = -1;
            LOG("sinden cal: shot %d at %.3f %.3f: border not seen (last %llu ms ago)", step, u, v,
                (unsigned long long)(age / 1000));
        } else if (fabsf(g_last_ok.aim_x - u) > 0.2f || fabsf(g_last_ok.aim_y - v) > 0.2f) {
            /* the gun pointed far from the target (a quick or bounced trigger pull) */
            r = -4;
            LOG("sinden cal: shot %d at %.3f %.3f rejected: the gun pointed at %.3f %.3f", step, u, v, g_last_ok.aim_x,
                g_last_ok.aim_y);
        } else {
            float cx = 0.5f * (float)(g_last_ok.img_w - 1), cy = 0.5f * (float)(g_last_ok.img_h - 1);
            if (g_cal_n < CAL_MAX) {
                g_cal_dx[g_cal_n] = x - cx;
                g_cal_dy[g_cal_n] = y - cy;
                g_cal_n++;
            }
            LOG("sinden cal: shot %d at %.3f %.3f: line of sight %.1f %.1f px from the image centre (aim was %.3f %.3f)",
                step, u, v, x - cx, y - cy, g_last_ok.aim_x, g_last_ok.aim_y);
        }
    }
    pthread_mutex_unlock(&g_mu);
    return r;
}

void scam_log_stats(void)
{
    if (!g_open)
        return;
    pthread_mutex_lock(&g_mu);
    double secs = (double)(now_us() - g_stat.since) / 1e6;
    unsigned n = g_stat.frames ? g_stat.frames : 1;
    LOG("sinden: %.1f fps, border %u/%u (%u off screen), last miss \"%s\", decode avg %u max %u us, find avg %u us, "
        "dropped %u, transfer errors %u",
        secs > 0 ? g_stat.frames / secs : 0.0, g_stat.ok, g_stat.frames, g_stat.off, g_stat.why ? g_stat.why : "-",
        g_stat.dec_sum / n, g_stat.dec_max, g_stat.find_sum / n, g_stat.dropped, g_stat.xfer_err);
    memset(&g_stat, 0, sizeof(g_stat));
    g_stat.since = now_us();
    pthread_mutex_unlock(&g_mu);
}
