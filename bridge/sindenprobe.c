/*
 * sindenprobe - read-only look at a Sinden Lightgun from PS5 OS (docs/sinden.md).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * 1. Resolves libSceUsbd's async and isochronous calls by name (libusb-1.0 names with the sce prefix), to
 *    learn whether a payload could stream UVC video at all.
 * 2. Lists every USB device; for the Sinden gun, its camera, its hub and the Caterina bootloader it dumps the
 *    device descriptor, the strings and every configuration descriptor in full (the UVC class-specific ones
 *    included), then decodes interfaces, alt settings, endpoints and the UVC formats and frame sizes.
 * Opening a device only reads it: no interface is claimed and no driver is detached, so the running reaperd
 * and the system are left alone. Log: /data/ps5-lightgun/sinden-probe.log. Exits when done.
 *
 * USB ids from sindenrs (https://github.com/schlarpc/sindenrs @ 9c287a7, MIT, src/ids.rs:4-60 and
 * udev/70-sinden-lightgun.rules), Copyright (c) 2026 Chaz Schlarp.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "log.h"
#include "usbd.h"

#define CTRL_TIMEOUT 1000

static const struct {
    uint16_t vid, pid;
    const char *what;
} known[] = {
    {0x16c0, 0x0f01, "Sinden gun (blue)"},   {0x16c0, 0x0f02, "Sinden gun (red)"},
    {0x16c0, 0x0f38, "Sinden gun (black)"},  {0x16c0, 0x0f39, "Sinden gun (player 2)"},
    {0x2341, 0x0036, "Sinden bootloader"},   {0x32e4, 0x9210, "Sinden camera"},
    {0x05a3, 0x9210, "Sinden camera"},       {0x16d0, 0x0109, "Sinden camera"},
    {0x16d0, 0x1098, "Sinden camera (seen 2026-12-03, not in sindenrs)"},
    {0x0424, 0x2512, "hub (Sinden internal?)"},
};

static const char *what_is(uint16_t vid, uint16_t pid)
{
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++)
        if (known[i].vid == vid && known[i].pid == pid)
            return known[i].what;
    return NULL;
}

static void probe_symbols(void)
{
    static const char *names[] = {
        "sceUsbdAllocTransfer", "sceUsbdFreeTransfer", "sceUsbdSubmitTransfer", "sceUsbdCancelTransfer",
        "sceUsbdFillIsoTransfer", "sceUsbdSetIsoPacketLengths", "sceUsbdGetIsoPacketBuffer",
        "sceUsbdGetIsoPacketBufferSimple", "sceUsbdFillBulkTransfer", "sceUsbdFillInterruptTransfer",
        "sceUsbdFillControlTransfer", "sceUsbdFillControlSetup", "sceUsbdControlTransferGetData",
        "sceUsbdControlTransferGetSetup", "sceUsbdHandleEvents", "sceUsbdHandleEventsTimeout",
        "sceUsbdHandleEventsLocked", "sceUsbdLockEvents", "sceUsbdUnlockEvents", "sceUsbdTryLockEvents",
        "sceUsbdLockEventWaiters", "sceUsbdUnlockEventWaiters", "sceUsbdWaitForEvent",
        "sceUsbdEventHandlerActive", "sceUsbdEventHandlingOk", "sceUsbdGetNextTimeout",
        "sceUsbdGetMaxIsoPacketSize", "sceUsbdGetMaxPacketSize", "sceUsbdSetInterfaceAltSetting",
        "sceUsbdSetConfiguration", "sceUsbdGetConfiguration", "sceUsbdGetActiveConfigDescriptor",
        "sceUsbdGetConfigDescriptor", "sceUsbdGetConfigDescriptorByValue", "sceUsbdFreeConfigDescriptor",
        "sceUsbdGetDescriptor", "sceUsbdGetStringDescriptor", "sceUsbdGetStringDescriptorAscii",
        "sceUsbdClearHalt", "sceUsbdResetDevice", "sceUsbdGetDevice", "sceUsbdRefDevice", "sceUsbdUnrefDevice",
        "sceUsbdCheckConnected", "sceUsbdGetDeviceSpeed", "sceUsbdGetPortNumbers", "sceUsbdGetParent",
        NULL};
    void *m = dlopen("libSceUsbd.sprx", RTLD_LAZY);
    if (!m)
        m = dlopen("/system/common/lib/libSceUsbd.sprx", RTLD_LAZY);
    if (!m) {
        LOG("sym: dlopen failed: %s", dlerror());
        return;
    }
    int found = 0, total = 0;
    for (int i = 0; names[i]; i++, total++) {
        void *p = dlsym(m, names[i]);
        found += p != NULL;
        LOG("sym: %-36s %s", names[i], p ? "found" : "-");
    }
    LOG("sym: %d of %d found", found, total);
}

static int get_string(usbd_handle *h, uint8_t idx, char *out, size_t size)
{
    out[0] = 0;
    if (!idx)
        return 0;
    uint8_t buf[255];
    int r = U.control_transfer(h, 0x80, 6, (uint16_t)(0x0300 | idx), 0x0409, buf, sizeof(buf), CTRL_TIMEOUT);
    if (r < 2)
        return -1;
    size_t n = 0;
    for (int i = 2; i + 1 < r && i < buf[0] && n + 1 < size; i += 2)
        out[n++] = (buf[i] >= 32 && buf[i] < 127 && !buf[i + 1]) ? (char)buf[i] : '?';
    out[n] = 0;
    return 0;
}

static const char *ep_type(uint8_t attr)
{
    static const char *t[] = {"control", "iso", "bulk", "interrupt"};
    return t[attr & 3];
}

/* UVC 1.5 VideoStreaming descriptor subtypes that describe formats and frames. */
static void decode_vs(const uint8_t *d)
{
    uint8_t sub = d[2];
    if (sub == 0x06 && d[0] >= 11) /* VS_FORMAT_MJPEG */
        LOG("cfg:       format %d MJPEG, %d frame sizes", d[3], d[4]);
    else if (sub == 0x04 && d[0] >= 27) /* VS_FORMAT_UNCOMPRESSED */
        LOG("cfg:       format %d uncompressed %.4s, %d bpp, %d frame sizes", d[3], (const char *)d + 5, d[21],
            d[4]);
    else if ((sub == 0x07 || sub == 0x05) && d[0] >= 26) { /* VS_FRAME_MJPEG / VS_FRAME_UNCOMPRESSED */
        unsigned w = d[5] | d[6] << 8, hgt = d[7] | d[8] << 8;
        unsigned def = d[21] | d[22] << 8 | d[23] << 16 | (unsigned)d[24] << 24;
        unsigned maxbuf = d[17] | d[18] << 8 | d[19] << 16 | (unsigned)d[20] << 24;
        char rates[160] = "";
        int n = d[25], pos = 0;
        if (n) /* discrete intervals in 100 ns */
            for (int i = 0; i < n && 26 + 4 * i + 3 < d[0]; i++) {
                const uint8_t *p = d + 26 + 4 * i;
                unsigned iv = p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24;
                pos += snprintf(rates + pos, sizeof(rates) - (size_t)pos, " %.1f", iv ? 1e7 / iv : 0.0);
                if (pos >= (int)sizeof(rates))
                    break;
            }
        LOG("cfg:         frame %d: %ux%u, default %.1f fps, max frame %u B, fps:%s", d[3], w, hgt,
            def ? 1e7 / def : 0.0, maxbuf, n ? rates : " continuous");
    } else if (sub == 0x01 && d[0] >= 13) /* VS_INPUT_HEADER */
        LOG("cfg:       VS input header: %d formats, endpoint 0x%02x", d[3], d[6]);
}

static void decode_config(const uint8_t *c, int len)
{
    int cls = -1, sub = -1;
    for (int i = 0; i + 2 <= len && c[i] >= 2 && i + c[i] <= len; i += c[i]) {
        const uint8_t *d = c + i;
        if (d[1] == 2 && d[0] >= 9)
            LOG("cfg:   configuration %d: %d interfaces, %s, %d mA", d[5], d[4],
                (d[7] & 0x40) ? "self-powered" : "bus-powered", d[8] * 2);
        else if (d[1] == 11 && d[0] >= 8)
            LOG("cfg:   association: interfaces %d..%d class %02x/%02x", d[2], d[2] + d[3] - 1, d[4], d[5]);
        else if (d[1] == 4 && d[0] >= 9) {
            cls = d[5];
            sub = d[6];
            LOG("cfg:   if%d alt %d: class %02x/%02x/%02x, %d endpoints", d[2], d[3], d[5], d[6], d[7], d[4]);
        } else if (d[1] == 5 && d[0] >= 7) {
            unsigned mps = d[4] | d[5] << 8;
            LOG("cfg:     ep 0x%02x %s %s, max packet %u x%u, interval %d", d[2], (d[2] & 0x80) ? "IN" : "OUT",
                ep_type(d[3]), mps & 0x7ff, 1 + ((mps >> 11) & 3), d[6]);
        } else if (d[1] == 0x24 && cls == 0x0e && sub == 2)
            decode_vs(d);
    }
}

static void dump_device(usbd_device *dev, const usbd_device_descriptor *dd, const char *what)
{
    LOG("dev: ---- %04x:%04x %s ----", dd->idVendor, dd->idProduct, what);
    log_hex("dev: device descriptor ", (const uint8_t *)dd, sizeof(*dd));
    LOG("dev: USB %x.%02x, class %02x/%02x/%02x, ep0 %d, %d configurations", dd->bcdUSB >> 8, dd->bcdUSB & 0xff,
        dd->bDeviceClass, dd->bDeviceSubClass, dd->bDeviceProtocol, dd->bMaxPacketSize0, dd->bNumConfigurations);
    usbd_handle *h = NULL;
    int r = U.open(dev, &h);
    if (r != 0 || !h) {
        LOG("dev: sceUsbdOpen = 0x%08x", (unsigned)r);
        return;
    }
    char man[96], prod[96], ser[96];
    get_string(h, dd->iManufacturer, man, sizeof(man));
    get_string(h, dd->iProduct, prod, sizeof(prod));
    get_string(h, dd->iSerialNumber, ser, sizeof(ser));
    LOG("dev: \"%s\" \"%s\" serial \"%s\"", man, prod, ser);
    for (int ci = 0; ci < dd->bNumConfigurations && ci < 4; ci++) {
        static uint8_t cfg[8192];
        r = U.control_transfer(h, 0x80, 6, (uint16_t)(0x0200 | ci), 0, cfg, 9, CTRL_TIMEOUT);
        int total = r >= 4 ? (cfg[2] | cfg[3] << 8) : -1;
        if (total > (int)sizeof(cfg))
            total = sizeof(cfg);
        if (total > 0)
            r = U.control_transfer(h, 0x80, 6, (uint16_t)(0x0200 | ci), 0, cfg, (uint16_t)total, CTRL_TIMEOUT);
        if (r <= 0) {
            LOG("dev: GET_DESCRIPTOR(config %d) = 0x%08x", ci, (unsigned)r);
            continue;
        }
        LOG("dev: configuration %d, %d bytes:", ci, r);
        for (int o = 0; o < r; o += 32) {
            char pre[32];
            snprintf(pre, sizeof(pre), "raw: %04x ", o);
            log_hex(pre, cfg + o, (size_t)(r - o < 32 ? r - o : 32));
        }
        decode_config(cfg, r);
    }
    for (int ifn = 0; ifn < 6 && U.kernel_driver_active; ifn++) {
        int k = U.kernel_driver_active(h, ifn);
        LOG("dev: if%d system driver active = 0x%08x", ifn, (unsigned)k);
    }
    U.close(h);
}

int main(void)
{
    log_open(REAPERD_DIR "/sinden-probe.log");
    LOG("sindenprobe: start (read-only: nothing is claimed or detached)");
    notify("Sinden probe running");
    if (usbd_load() != 0) {
        notify("Sinden probe: libSceUsbd failed");
        log_close();
        return 1;
    }
    probe_symbols();
    int hits = 0;
    for (int pass = 0; pass < 10 && !hits; pass++) {
        usbd_device **list = NULL;
        long n = U.get_device_list(&list);
        if (n < 0 || !list) {
            LOG("scan: sceUsbdGetDeviceList = %ld", n);
            break;
        }
        LOG("scan: pass %d, %ld USB devices", pass, n);
        for (long i = 0; i < n; i++) {
            usbd_device_descriptor dd;
            memset(&dd, 0, sizeof(dd));
            if (U.get_device_descriptor(list[i], &dd) != 0)
                continue;
            const char *what = what_is(dd.idVendor, dd.idProduct);
            if (pass == 0)
                LOG("scan:   bus %d addr %d  %04x:%04x class %02x%s%s",
                    U.get_bus_number ? U.get_bus_number(list[i]) : -1,
                    U.get_device_address ? U.get_device_address(list[i]) : -1, dd.idVendor, dd.idProduct,
                    dd.bDeviceClass, what ? "  <- " : "", what ? what : "");
            if (what && dd.idVendor != 0x0424) {
                dump_device(list[i], &dd, what);
                hits++;
            } else if (what && pass == 0)
                dump_device(list[i], &dd, what);
        }
        U.free_device_list(list, 1);
        if (!hits) {
            LOG("scan: no Sinden device yet; retrying in 3 s");
            sleep(3);
        }
    }
    LOG("sindenprobe: done, %d Sinden devices dumped", hits);
    notify(hits ? "Sinden probe done" : "Sinden probe: no Sinden found");
    if (U.exit)
        U.exit();
    log_close();
    return 0;
}
