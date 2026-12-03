/*
 * sindencam - first video from the Sinden camera over libSceUsbd isochronous transfers.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Takes the camera's streaming interface (no system driver is bound to it, measured 2026-12-03), negotiates
 * MJPEG (frame size from sindencam.conf, default 640x480) at 60 fps with UVC probe/commit on iso alt 1, streams and
 * counts whole frames per second. Saves a few frames as /data/ps5-lightgun/sinden-frame-N.jpg. Then cancels the
 * transfers, puts the interface back to alt 0 (no bandwidth) and exits. The gun itself is not touched.
 * Log: /data/ps5-lightgun/sinden-cam.log.
 *
 * libSceUsbd is libusb-1.0 with other names (usbd.h). The transfer struct below is libusb's public
 * struct libusb_transfer / libusb_iso_packet_descriptor (libusb.h, LGPL-2.1+, and FreeBSD's libusb.h, same
 * layout); the layout is checked at run time after Fill before anything is submitted.
 * UVC: USB Video Class 1.1, section 4.3.1.1 (Video Probe and Commit Controls) and 2.4.3.3 (payload header).
 */
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "log.h"
#include "sinden_vision.h"
#include "usbd.h"

#define CAM_VID 0x16d0
#define CAM_PID 0x1098
#define VS_IF 1
#define VS_EP 0x81
#define RUN_SECONDS 15
#define NXFER 8
#define NPKT 32
#define FRAME_MAX (640 * 480 * 2)
#define SAVE_MAX 4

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
    void (*free_)(Xfer *);
    int (*submit)(Xfer *);
    int (*cancel)(Xfer *);
    void (*fill_iso)(Xfer *, usbd_handle *, unsigned char, unsigned char *, int, int, xfer_cb, void *, unsigned);
    void (*set_iso_lengths)(Xfer *, unsigned);
    int (*handle_events)(void *ctx);
    int (*set_alt)(usbd_handle *, int, int);
} A;

static volatile int g_stop, g_inflight, g_events_run = 1;
static int g_pkt;

/* Frame assembly and statistics; touched only from the event thread except the totals read at the end. */
static uint8_t *g_frame;
static size_t g_flen;
static int g_fid = -1, g_overflow;
static unsigned long g_frames, g_jpegs, g_bytes, g_pk_ok, g_pk_err, g_pk_empty, g_hdr_err, g_xfer_err;
static uint8_t *g_save[SAVE_MAX];
static size_t g_save_len[SAVE_MAX];
static int g_nsave;
static unsigned long g_sizes_sum, g_sizes_n;
static int g_nerrlog, g_saving;
static volatile int g_save_next;
static unsigned g_exposure = 18;

/* Vision hand-off: the event thread copies a whole JPEG here when the vision thread is idle. */
static uint8_t g_vbuf[FRAME_MAX];
static size_t g_vlen;
static volatile int g_vfull, g_vrun = 1;
static unsigned long g_vdrop;
static pthread_mutex_t g_vmu = PTHREAD_MUTEX_INITIALIZER;
static struct {
    unsigned long frames, ok;
    double sx, sy;
    unsigned dec_max, find_max, dec_sum, find_sum;
    SvResult last;
} g_vs;

static uint8_t *g_fail[SAVE_MAX];
static size_t g_fail_len[SAVE_MAX];
static const char *g_fail_why[SAVE_MAX];
static int g_nfail;

static void *vision_thread(void *arg)
{
    (void)arg;
    unsigned long seen = 0, last_fail = 0;
    SvConfig cfg;
    sv_default_config(&cfg);
    while (g_vrun) {
        if (!g_vfull) {
            usleep(1000);
            continue;
        }
        SvResult r;
        sv_process_jpeg(&cfg, g_vbuf, g_vlen, &r, NULL);
        seen++;
        /* keep up to four failed frames, at least 20 frames apart, for analysis on the host */
        if (!r.ok && seen > 30 && g_nfail < SAVE_MAX && seen - last_fail > 20) {
            g_fail[g_nfail] = malloc(g_vlen);
            if (g_fail[g_nfail]) {
                memcpy(g_fail[g_nfail], g_vbuf, g_vlen);
                g_fail_len[g_nfail] = g_vlen;
                g_fail_why[g_nfail++] = r.why;
                last_fail = seen;
            }
        }
        pthread_mutex_lock(&g_vmu);
        g_vs.frames++;
        g_vs.dec_sum += r.decode_us;
        g_vs.find_sum += r.find_us;
        if (r.decode_us > g_vs.dec_max)
            g_vs.dec_max = r.decode_us;
        if (r.find_us > g_vs.find_max)
            g_vs.find_max = r.find_us;
        if (r.ok) {
            g_vs.ok++;
            g_vs.sx += r.aim_x;
            g_vs.sy += r.aim_y;
        }
        g_vs.last = r;
        pthread_mutex_unlock(&g_vmu);
        __sync_synchronize();
        g_vfull = 0;
    }
    return NULL;
}

static void vision_report(const char *when)
{
    pthread_mutex_lock(&g_vmu);
    unsigned long n = g_vs.frames ? g_vs.frames : 1;
    const SvResult *l = &g_vs.last;
    if (g_vs.ok)
        LOG("vis: %s  ok %lu/%lu  mean aim %.3f %.3f  last %s aim %.3f %.3f t %d rms %.2f %.2f %.2f %.2f  decode avg %lu "
            "max %u us  find avg %lu max %u us  dropped %lu",
            when, g_vs.ok, g_vs.frames, g_vs.sx / g_vs.ok, g_vs.sy / g_vs.ok, l->why, l->aim_x, l->aim_y, l->threshold,
            l->edge_rms[0], l->edge_rms[1], l->edge_rms[2], l->edge_rms[3], g_vs.dec_sum / n, g_vs.dec_max,
            g_vs.find_sum / n, g_vs.find_max, g_vdrop);
    else
        LOG("vis: %s  ok 0/%lu  last %s t %d comps %d  decode avg %lu max %u us  find avg %lu max %u us  dropped %lu",
            when, g_vs.frames, l->why ? l->why : "-", l->threshold, l->components, g_vs.dec_sum / n, g_vs.dec_max,
            g_vs.find_sum / n, g_vs.find_max, g_vdrop);
    memset(&g_vs, 0, sizeof(g_vs));
    pthread_mutex_unlock(&g_vmu);
}

static void frame_done(void)
{
    if (g_flen > 0) {
        g_frames++;
        int jpeg = g_flen > 4 && g_frame[0] == 0xFF && g_frame[1] == 0xD8;
        g_jpegs += jpeg;
        if (jpeg) {
            g_sizes_sum += g_flen;
            g_sizes_n++;
            if (!g_overflow && g_flen <= sizeof(g_vbuf)) {
                if (!g_vfull) {
                    memcpy(g_vbuf, g_frame, g_flen);
                    g_vlen = g_flen;
                    __sync_synchronize();
                    g_vfull = 1;
                } else
                    g_vdrop++;
            }
        }
        /* keep frames 30, 120, 300 and 540 (0.5 s, 2 s, 5 s, 9 s at 60 fps) */
        if (jpeg && g_saving && !g_overflow && g_nsave < SAVE_MAX && g_save_next) {
            g_save_next = 0;
            g_save[g_nsave] = malloc(g_flen);
            if (g_save[g_nsave]) {
                memcpy(g_save[g_nsave], g_frame, g_flen);
                g_save_len[g_nsave++] = g_flen;
            }
        }
    }
    g_flen = 0;
    g_overflow = 0;
}

static void on_xfer(Xfer *t)
{
    if (t->status == 0) {
        for (int i = 0; i < t->num_iso_packets; i++) {
            IsoDesc *d = &t->iso[i];
            if (d->status != 0) {
                if (g_pk_err < 3)
                    LOG("xfer: packet %d status %d actual %u", i, d->status, d->actual_length);
                g_pk_err++;
                continue;
            }
            if (d->actual_length == 0) {
                g_pk_empty++;
                continue;
            }
            g_pk_ok++;
            const uint8_t *p = t->buffer + (size_t)i * (size_t)g_pkt;
            unsigned hl = p[0];
            if (hl < 2 || hl > d->actual_length) {
                g_hdr_err++;
                continue;
            }
            uint8_t bfh = p[1];
            int fid = bfh & 1;
            if (g_fid >= 0 && fid != g_fid)
                frame_done();
            g_fid = fid;
            if (bfh & 0x40) /* error bit: drop this frame */
                g_overflow = 1;
            size_t n = d->actual_length - hl;
            g_bytes += n;
            if (g_flen + n <= FRAME_MAX)
                memcpy(g_frame + g_flen, p + hl, n);
            else
                g_overflow = 1;
            g_flen += n;
            if (bfh & 0x02) /* end of frame */
                frame_done();
        }
    } else if (t->status != 3) { /* 3 = cancelled */
        g_xfer_err++;
        if (g_nerrlog < 4) { /* libusb: 1 error, 2 timeout, 4 stall, 5 no device, 6 overflow */
            g_nerrlog++;
            LOG("xfer: status %d, actual %d; packets: %u/%u st %d, %u/%u st %d, %u/%u st %d", t->status,
                t->actual_length, t->iso[0].actual_length, t->iso[0].length, t->iso[0].status,
                t->iso[1].actual_length, t->iso[1].length, t->iso[1].status,
                t->iso[t->num_iso_packets - 1].actual_length, t->iso[t->num_iso_packets - 1].length,
                t->iso[t->num_iso_packets - 1].status);
        }
    }
    if (!g_stop && A.submit(t) == 0)
        return;
    __sync_fetch_and_sub(&g_inflight, 1);
}

static void *event_thread(void *arg)
{
    (void)arg;
    while (g_events_run)
        A.handle_events(NULL);
    return NULL;
}

static int ctrl(usbd_handle *h, uint8_t rt, uint8_t req, uint16_t val, uint16_t idx, uint8_t *d, uint16_t len)
{
    return U.control_transfer(h, rt, req, val, idx, d, len, 1000);
}

static int resolve(void)
{
    void *m = dlopen("libSceUsbd.sprx", RTLD_LAZY);
    if (!m)
        m = dlopen("/system/common/lib/libSceUsbd.sprx", RTLD_LAZY);
    if (!m)
        return -1;
    *(void **)&A.alloc = dlsym(m, "sceUsbdAllocTransfer");
    *(void **)&A.free_ = dlsym(m, "sceUsbdFreeTransfer");
    *(void **)&A.submit = dlsym(m, "sceUsbdSubmitTransfer");
    *(void **)&A.cancel = dlsym(m, "sceUsbdCancelTransfer");
    *(void **)&A.fill_iso = dlsym(m, "sceUsbdFillIsoTransfer");
    *(void **)&A.set_iso_lengths = dlsym(m, "sceUsbdSetIsoPacketLengths");
    *(void **)&A.handle_events = dlsym(m, "sceUsbdHandleEvents");
    *(void **)&A.set_alt = dlsym(m, "sceUsbdSetInterfaceAltSetting");
    return A.alloc && A.free_ && A.submit && A.cancel && A.fill_iso && A.set_iso_lengths && A.handle_events &&
                   A.set_alt
               ? 0
               : -1;
}

static void save_frames(void)
{
    for (int i = 0; i < g_nfail; i++) {
        char path[96];
        snprintf(path, sizeof(path), REAPERD_DIR "/sinden-fail-%d.jpg", i);
        FILE *f = fopen(path, "wb");
        if (f) {
            fwrite(g_fail[i], 1, g_fail_len[i], f);
            fclose(f);
        }
        LOG("saved %s (%zu bytes, tracker: %s)%s", path, g_fail_len[i], g_fail_why[i], f ? "" : " FAILED");
    }
    for (int i = 0; i < g_nsave; i++) {
        char path[96];
        snprintf(path, sizeof(path), REAPERD_DIR "/sinden-frame-%d.jpg", i);
        FILE *f = fopen(path, "wb");
        if (f) {
            fwrite(g_save[i], 1, g_save_len[i], f);
            fclose(f);
        }
        unsigned w = 0, hh = 0;
        for (size_t k = 2; k + 8 < g_save_len[i]; k++)
            if (g_save[i][k] == 0xFF && (g_save[i][k + 1] == 0xC0 || g_save[i][k + 1] == 0xC2)) {
                hh = g_save[i][k + 5] << 8 | g_save[i][k + 6];
                w = g_save[i][k + 7] << 8 | g_save[i][k + 8];
                break;
            }
        LOG("saved %s (%zu bytes, %ux%u)%s", path, g_save_len[i], w, hh, f ? "" : " FAILED");
        free(g_save[i]);
    }
}

/* UVC 1.0 controls of this camera (decoded from its VC descriptors, 2026-12-03): camera terminal 1 (AE mode,
 * AE priority, exposure time absolute), processing unit 2 (brightness, contrast, hue, saturation, sharpness,
 * gamma, white balance, backlight, gain, power line). Requests: UVC 1.1 sections 4.2.2.1 and 4.2.2.3. */
static int uvc_get(usbd_handle *h, uint8_t req, uint8_t unit, uint8_t cs, int len, long *out)
{
    uint8_t b[4] = {0, 0, 0, 0};
    int r = ctrl(h, 0xA1, req, (uint16_t)(cs << 8), (uint16_t)(unit << 8), b, (uint16_t)len);
    long v = len == 1 ? b[0] : len == 2 ? (int16_t)(b[0] | b[1] << 8) : (long)(b[0] | b[1] << 8 | b[2] << 16 | (unsigned)b[3] << 24);
    *out = v;
    return r;
}

static void uvc_show(usbd_handle *h, const char *name, uint8_t unit, uint8_t cs, int len)
{
    long cur = 0, mn = 0, mx = 0, def = 0;
    int r = uvc_get(h, 0x81, unit, cs, len, &cur);
    uvc_get(h, 0x82, unit, cs, len, &mn);
    uvc_get(h, 0x83, unit, cs, len, &mx);
    uvc_get(h, 0x87, unit, cs, len, &def);
    if (r < 0)
        LOG("ctl: %-14s GET_CUR = 0x%08x", name, (unsigned)r);
    else
        LOG("ctl: %-14s cur %ld  min %ld  max %ld  def %ld", name, cur, mn, mx, def);
}

static void uvc_controls(usbd_handle *h)
{
    long ae = 0;
    int r = uvc_get(h, 0x81, 1, 0x02, 1, &ae);
    long aeres = 0;
    uvc_get(h, 0x84, 1, 0x02, 1, &aeres); /* GET_RES of AE mode = bitmap of supported modes */
    LOG("ctl: AE mode       cur %ld (1 manual, 2 auto, 4 shutter prio, 8 aperture prio), supported 0x%02lx, r %d", ae,
        aeres, r);
    uvc_show(h, "exposure", 1, 0x04, 4);
    uvc_show(h, "brightness", 2, 0x02, 2);
    uvc_show(h, "contrast", 2, 0x03, 2);
    uvc_show(h, "gain", 2, 0x04, 2);
    uvc_show(h, "gamma", 2, 0x09, 2);
    uvc_show(h, "sharpness", 2, 0x08, 2);
    uvc_show(h, "backlight", 2, 0x01, 2);
}

static void uvc_auto_exposure(usbd_handle *h)
{
    long sup = 0;
    uvc_get(h, 0x84, 1, 0x02, 1, &sup);
    uint8_t mode = (sup & 8) ? 8 : (sup & 2) ? 2 : 8;
    int r = ctrl(h, 0x21, 0x01, 0x02 << 8, 1 << 8, &mode, 1);
    long now = 0;
    uvc_get(h, 0x81, 1, 0x02, 1, &now);
    LOG("ctl: set AE mode %d = %d, now %ld", mode, r, now);
}

static int negotiate(usbd_handle *h, int frame_index, unsigned *maxpayload)
{
    /* UVC probe/commit. GET_LEN says how long this camera's control block is (26 for UVC 1.0, 34 for 1.1). */
    uint8_t lenb[2] = {0, 0};
    int r = ctrl(h, 0xA1, 0x85, 0x0100, VS_IF, lenb, 2);
    int plen = r == 2 ? (lenb[0] | lenb[1] << 8) : 26;
    if (plen < 26 || plen > 48)
        plen = 26;
    uint8_t pr[48];
    memset(pr, 0, sizeof(pr));
    pr[0] = 1;                        /* bmHint: keep dwFrameInterval */
    pr[2] = 1;                        /* bFormatIndex: MJPEG */
    pr[3] = (uint8_t)frame_index;     /* 1 = 640x480, 2 = 320x240, 3 = 160x120 */
    const unsigned interval = 166666; /* 60 fps in 100 ns */
    memcpy(pr + 4, &interval, 4);
    r = ctrl(h, 0x21, 0x01, 0x0100, VS_IF, pr, (uint16_t)plen);
    r = ctrl(h, 0xA1, 0x81, 0x0100, VS_IF, pr, (uint16_t)plen);
    unsigned iv, maxframe;
    memcpy(&iv, pr + 4, 4);
    memcpy(&maxframe, pr + 18, 4);
    memcpy(maxpayload, pr + 22, 4);
    LOG("uvc: probe -> format %d frame %d, %.1f fps, max frame %u B, max payload %u B", pr[2], pr[3],
        iv ? 1e7 / iv : 0.0, maxframe, *maxpayload);
    r = ctrl(h, 0x21, 0x01, 0x0200, VS_IF, pr, (uint16_t)plen);
    LOG("uvc: commit = %d", r);
    return r < 0 ? -1 : 0;
}

static void reset_stats(void)
{
    g_flen = 0;
    g_fid = -1;
    g_overflow = 0;
    g_frames = g_jpegs = g_bytes = g_pk_ok = g_pk_err = g_pk_empty = g_hdr_err = g_xfer_err = 0;
    g_sizes_sum = g_sizes_n = 0;
    g_nerrlog = 0;
    g_stop = 0;
}

/* One streaming run; returns whole JPEG frames received. */
static unsigned long run(usbd_handle *h, int frame_index, int alt, int npkt, int seconds)
{
    LOG("==== run: frame %d, alt %d, %d packets per transfer, %d s ====", frame_index, alt, npkt, seconds);
    unsigned maxpayload = 0;
    /* Alt 0 first: a camera left streaming (alt 1) by an earlier process ignores a new commit and keeps the
     * old frame size (seen 2026-12-03: 160x120 frames after committing 640x480). No transfers exist yet, so
     * this is not the SetInterfaceAltSetting-after-cancel that crashed. */
    LOG("uvc: set interface %d alt 0 = 0x%08x", VS_IF, (unsigned)A.set_alt(h, VS_IF, 0));
    uvc_controls(h);
    uvc_auto_exposure(h);
    if (negotiate(h, frame_index, &maxpayload) != 0)
        return 0;
    g_pkt = 1020 * alt;
    int r = A.set_alt(h, VS_IF, alt);
    LOG("uvc: set interface %d alt %d = 0x%08x (packet %d B, camera wants %u)", VS_IF, alt, (unsigned)r, g_pkt,
        maxpayload);
    if (r != 0)
        return 0;
    reset_stats();
    Xfer *x[NXFER] = {0};
    unsigned char *buf[NXFER] = {0};
    int ok = 0;
    for (int i = 0; i < NXFER; i++) {
        x[i] = A.alloc(npkt);
        buf[i] = malloc((size_t)g_pkt * (size_t)npkt);
        if (!x[i] || !buf[i])
            break;
        A.fill_iso(x[i], h, VS_EP, buf[i], g_pkt * npkt, npkt, on_xfer, NULL, 0);
        A.set_iso_lengths(x[i], (unsigned)g_pkt);
        if (x[i]->endpoint != VS_EP || x[i]->type != 1 || x[i]->num_iso_packets != npkt ||
            x[i]->buffer != buf[i] || x[i]->iso[0].length != (unsigned)g_pkt) {
            LOG("xfer: struct layout differs from libusb's; not submitting");
            break;
        }
        __sync_fetch_and_add(&g_inflight, 1);
        r = A.submit(x[i]);
        if (r != 0) {
            __sync_fetch_and_sub(&g_inflight, 1);
            LOG("xfer: submit %d = 0x%08x", i, (unsigned)r);
            break;
        }
        ok++;
    }
    LOG("xfer: %d of %d transfers submitted", ok, NXFER);
    /* Fixed manual exposure (sindencam.conf exposure=, default 18 = 1.8 ms: the TV stands out, the room stays
     * dark, 2026-12-03); frames saved at 2, 6, 10 and 14 s; tracker results twice a second. */
    {
        uint8_t manual = 1;
        int r1 = ctrl(h, 0x21, 0x01, 0x02 << 8, 1 << 8, &manual, 1);
        uint8_t ev[4];
        memcpy(ev, &g_exposure, 4);
        int r2 = ctrl(h, 0x21, 0x01, 0x04 << 8, 1 << 8, ev, 4);
        long cur = 0;
        uvc_get(h, 0x81, 1, 0x04, 4, &cur);
        LOG("ctl: manual %d, exposure %u -> %d, now %ld", r1, g_exposure, r2, cur);
    }
    pthread_t vt;
    pthread_create(&vt, NULL, vision_thread, NULL);
    unsigned long last = 0;
    for (int s = 0; ok && s < seconds; s++) {
        if (s % 4 == 1)
            g_save_next = 1;
        usleep(500000);
        char when[16];
        snprintf(when, sizeof(when), "%2d.5 s", s);
        vision_report(when);
        usleep(500000);
        snprintf(when, sizeof(when), "%2d.0 s", s + 1);
        vision_report(when);
        unsigned long fr = g_jpegs;
        LOG("stat: %2d s  jpeg %lu/s (frames %lu)  avg %lu B  packets ok %lu empty %lu err %lu  hdr err %lu  xfer err "
            "%lu  bytes %lu",
            s + 1, fr - last, g_frames, g_sizes_n ? g_sizes_sum / g_sizes_n : 0, g_pk_ok, g_pk_empty, g_pk_err,
            g_hdr_err, g_xfer_err, g_bytes);
        last = fr;
    }
    g_vrun = 0;
    pthread_join(vt, NULL);
    /* Stop by not resubmitting and let the transfers drain. Cancelling and then SetInterfaceAltSetting(0)
     * crashed inside libSceUsbd (null write, 2026-12-03), so neither is done: the process exits and the
     * kernel closes the endpoint. */
    g_stop = 1;
    for (int w = 0; w < 200 && g_inflight > 0; w++)
        usleep(10000);
    LOG("xfer: drained, %d still in flight", g_inflight);
    LOG("run result: %lu whole JPEG frames", g_jpegs);
    return g_jpegs;
}

static int stream(usbd_handle *h)
{
    g_frame = malloc(FRAME_MAX);
    pthread_t ev;
    pthread_create(&ev, NULL, event_thread, NULL);
    /* One run per process (see the end of run()). Alt 2 and 3 fail: the kernel cannot allocate their DMA
     * buffers (usb_pc_alloc_mem: bus_dmamem_alloc(12) in klog, every transfer status 1); alt 1 works. */
    int frame = 1, alt = 1, npkt = 8, seconds = RUN_SECONDS;
    FILE *cf = fopen(REAPERD_DIR "/sindencam.conf", "r");
    if (cf) {
        if (fscanf(cf, "frame=%d alt=%d npkt=%d seconds=%d exposure=%u", &frame, &alt, &npkt, &seconds, &g_exposure) != 5)
            LOG("conf: expected \"frame=N alt=N npkt=N seconds=N exposure=N\"; using what was read");
        fclose(cf);
    }
    if (alt < 1 || alt > 3) alt = 1;
    if (npkt < 1 || npkt > 64) npkt = 8;
    if (seconds < 1 || seconds > 60) seconds = RUN_SECONDS;
    g_saving = 1;
    unsigned long got = run(h, frame, alt, npkt, seconds);
    pthread_detach(ev); /* it may sit in HandleEvents until the process exits */
    save_frames();
    LOG("result: %lu whole JPEG frames in %d s", got, seconds);
    return 0;
}

int main(void)
{
    log_open(REAPERD_DIR "/sinden-cam.log");
    LOG("sindencam: start");
    notify("Sinden camera test: 10 s");
    if (usbd_load() != 0 || resolve() != 0) {
        LOG("sindencam: libSceUsbd or its async calls missing");
        log_close();
        return 1;
    }
    usbd_handle *h = U.open_vid_pid ? U.open_vid_pid(CAM_VID, CAM_PID) : NULL;
    if (!h) {
        LOG("sindencam: camera %04x:%04x not found", CAM_VID, CAM_PID);
        notify("Sinden camera not found");
        log_close();
        return 1;
    }
    int k = U.kernel_driver_active ? U.kernel_driver_active(h, VS_IF) : 0;
    int r = U.claim_interface(h, VS_IF);
    LOG("sindencam: if%d system driver %d, claim = 0x%08x", VS_IF, k, (unsigned)r);
    if (r == 0)
        stream(h);
    notify(g_jpegs ? "Sinden camera test done" : "Sinden camera test: no frames");
    LOG("sindencam: done");
    log_close();
    _exit(0); /* no Release/Close/SetInterfaceAltSetting after streaming: see run() */
}
