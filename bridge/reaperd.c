/*
 * reaperd - RS3 Reaper light-gun bridge for PS5 OS.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A payload, started outside the title sandbox (file manager "Launch ELF",
 * Payload Manager or elfldr). It claims the gun over libSceUsbd and publishes
 * its state to titles over localhost UDP (common/reaper_link.h). Starting it
 * again replaces the running copy. The single-instance hand-over and the
 * UDP/TCP shape follow the Buzz! bridge
 * (github.com/slashbot28/Buzz-USB-drivers-for-PS5 @ 4219a8f, GPL-3.0-or-later).
 *
 * Probe build (reaperd-probe.elf, -DREAPERD_PROBE=1): lists every USB device,
 * dumps the gun's descriptors and every changed raw report, and exits after
 * PROBE_SECONDS, giving the gun back. Watch with: nc <ps5> 47013
 *
 * Optional /data/ps5-lightgun/reaperd.conf, one "key=value" per line:
 *   vidpid=XXXX:YYYY   also accept this device (if the name does not match)
 *   probe=1            probe logging in the normal build
 *   seconds=N          exit after N seconds (probe default 120, else never)
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../common/reaper_link.h"
#include "gun.h"
#include "log.h"
#include "klog.h"
#include "sinden_cam.h"
#include "usbd.h"

#ifndef REAPERD_PROBE
#define REAPERD_PROBE 0
#endif
#define PROBE_SECONDS 120
#define VERSION "0.2.0"

#define SCAN_INTERVAL_US 1000000u
#define HEARTBEAT_US 50000u
#define LOOP_SLEEP_US 1000u

static int g_cmd = -1, g_out = -1;
static struct sockaddr_in g_peer; /* last title that said hello */
static int g_have_peer;
static volatile int g_quit;

static void read_config(GunConfig *cfg, int *seconds)
{
    FILE *f = fopen(REAPERD_DIR "/reaperd.conf", "r");
    if (!f)
        return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        unsigned a, b;
        int n;
        if (sscanf(line, "vidpid=%x:%x", &a, &b) == 2) {
            cfg->vid = (uint16_t)a;
            cfg->pid = (uint16_t)b;
        } else if (sscanf(line, "probe=%d", &n) == 1) {
            cfg->probe = n != 0;
        } else if (sscanf(line, "seconds=%d", &n) == 1) {
            *seconds = n;
        }
    }
    fclose(f);
}

static int udp_socket(int port)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0)
        return -1;
    if (port) {
        int one = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
            close(s);
            return -1;
        }
    }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    return s;
}

/* Tells a running copy to quit, then waits until its command port is free. */
static int take_over(void)
{
    int s = udp_socket(0);
    if (s >= 0) {
        RlCommand c;
        memset(&c, 0, sizeof(c));
        c.magic = RL_CMD_MAGIC;
        c.op = RL_OP_QUIT;
        /* our pid: loopback delivery on the PS5 is late enough that, with no old copy running, our own QUIT
         * reached our freshly bound command port and stopped us (2026-12-03, right after a PS5 restart) */
        int32_t pid = (int32_t)getpid();
        memcpy(c.data, &pid, sizeof(pid));
        c.len = sizeof(pid);
        struct sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_port = htons(RL_PORT_CMD);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sendto(s, &c, sizeof(c), 0, (struct sockaddr *)&a, sizeof(a));
        close(s);
    }
    for (int i = 0; i < 40; i++) { /* up to 4 s */
        g_cmd = udp_socket(RL_PORT_CMD);
        if (g_cmd >= 0)
            return 0;
        usleep(100000);
    }
    return -1;
}

static void publish(const RlState *st)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(RL_PORT_STATE);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sendto(g_out, st, sizeof(*st), 0, (struct sockaddr *)&a, sizeof(a));
    if (g_have_peer && !(g_peer.sin_addr.s_addr == a.sin_addr.s_addr && g_peer.sin_port == a.sin_port))
        sendto(g_out, st, sizeof(*st), 0, (struct sockaddr *)&g_peer, sizeof(g_peer));
}

static void poll_commands(void)
{
    for (;;) {
        RlCommand c;
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        ssize_t n = recvfrom(g_cmd, &c, sizeof(c), 0, (struct sockaddr *)&from, &fl);
        if (n < 0)
            return;
        if (n != (ssize_t)sizeof(c) || c.magic != RL_CMD_MAGIC)
            continue;
        switch (c.op) {
        case RL_OP_HELLO:
            if (!g_have_peer || g_peer.sin_port != from.sin_port)
                LOG("link: title hello from port %u", ntohs(from.sin_port));
            g_peer = from;
            g_have_peer = 1;
            break;
        case RL_OP_CAL:
            gun_cal(c.arg);
            break;
        case RL_OP_SERIAL:
            if (c.len > 0 && c.len <= sizeof(c.data))
                gun_serial(c.data, c.len);
            break;
        case RL_OP_SCAL: {
            float u = (float)(c.data[0] | c.data[1] << 8) / 65535.0f;
            float v = (float)(c.data[2] | c.data[3] << 8) / 65535.0f;
            gun_set_cal_result(c.data[4], scam_cal(c.arg, u, v));
            break;
        }
        case RL_OP_LOG:
            if (c.len > 0 && c.len <= sizeof(c.data))
                LOG("title: %.*s", (int)c.len, (const char *)c.data);
            break;
        case RL_OP_QUIT: {
            int32_t pid = 0;
            if (c.len >= sizeof(pid))
                memcpy(&pid, c.data, sizeof(pid));
            if (pid == (int32_t)getpid()) {
                LOG("link: ignoring our own quit message");
                break;
            }
            LOG("link: quit requested by pid %d (a new copy is starting?)", (int)pid);
            g_quit = 1;
            break;
        }
        default:
            break;
        }
    }
}

static void on_signal(int sig)
{
    (void)sig;
    g_quit = 1;
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    mkdir(REAPERD_DIR, 0777);

    GunConfig cfg = {.probe = REAPERD_PROBE};
    int seconds = REAPERD_PROBE ? PROBE_SECONDS : 0;
    read_config(&cfg, &seconds);

    int other = take_over(); /* before opening the log, so the old copy closes its file first */
    log_open(cfg.probe ? REAPERD_DIR "/reaperd-probe.log" : REAPERD_DIR "/reaperd.log");
    LOG("reaperd %s%s starting (seconds=%d, vidpid=%04x:%04x)", VERSION, cfg.probe ? " probe" : "", seconds,
        cfg.vid, cfg.pid);
    if (other < 0) {
        LOG("link: command port %d still busy, giving up", RL_PORT_CMD);
        notify("reaperd: another copy is still running");
        log_close();
        return 1;
    }
    klog_start();
    for (int i = 0; i < 30 && log_listen(RL_PORT_LOG) != 0; i++)
        usleep(100000);
    g_out = udp_socket(0);

    if (usbd_load() != 0) {
        notify("reaperd: libSceUsbd not available");
        log_close();
        return 1;
    }
    gun_init(&cfg);
    scam_init(gun_set_aim);
    notify(cfg.probe ? "reaperd probe running (nc <ps5> 47013)" : "reaperd running: plug in a Reaper or a Sinden");

    uint64_t start = now_us(), last_scan = 0, last_pub = 0, last_cam_scan = 0, last_cam_stats = 0;
    /* Leaks on purpose (handles left open after streaming, see scam_close) use up the kernel's USB DMA memory;
     * an early version reopened it in a loop until nothing on the bus worked (klog: usb_pc_alloc_mem Fail),
     * and that memory only came back with a console restart. So: one camera
     * start per gun connection, at most CAM_MAX_STARTS per process, and back off when the gun keeps dropping. */
    enum { CAM_MAX_STARTS = 4 };
    int cam_starts = 0, cam_allowed = 0, quick_losses = 0, was_open = 0, cam_limit_logged = 0;
    uint64_t gun_opened_at = 0, scan_interval = SCAN_INTERVAL_US;
    uint32_t seq = 0;
    RlState st;
    while (!g_quit) {
        uint64_t t = now_us();
        log_poll_accept();
        poll_commands();
        if (gun_is_open() && gun_lost()) {
            gun_close("lost");
            if (t - gun_opened_at < 5000000u) {
                quick_losses++;
                scan_interval = quick_losses >= 3 ? 30000000u : SCAN_INTERVAL_US;
                if (quick_losses == 3)
                    LOG("gun: dropped 3 times right after opening, scanning every 30 s now");
            }
        }
        if (was_open && gun_is_open() && t - gun_opened_at > 20000000u && quick_losses) {
            quick_losses = 0;
            scan_interval = SCAN_INTERVAL_US;
        }
        if (!gun_is_open() && t - last_scan >= scan_interval) {
            last_scan = t;
            gun_scan();
            if (gun_is_open()) {
                gun_opened_at = t;
                cam_allowed = 1; /* a new connection of the gun: its camera may be (re)started once */
            }
        }
        was_open = gun_is_open();
        /* Sinden: the camera is a separate USB device inside the gun */
        if (scam_is_open() && (scam_lost() || !gun_is_sinden())) {
            scam_close(scam_lost() ? "lost" : "gun gone");
            gun_set_camera(0);
        }
        if (gun_is_sinden() && gun_sinden_settled() && !scam_is_open() && cam_allowed &&
            t - last_cam_scan >= SCAN_INTERVAL_US) {
            last_cam_scan = t;
            if (cam_starts >= CAM_MAX_STARTS) {
                if (!cam_limit_logged++) {
                    LOG("sinden: camera started %d times in this run; not again, to save USB memory. Restart "
                        "reaperd (tools/launch.sh bridge) to free it.", cam_starts);
                    notify("Sinden camera: restart the bridge");
                }
            } else {
                cam_starts++; /* a failed start leaks too */
                cam_allowed = 0;
                if (scam_scan())
                    gun_set_camera(1);
            }
        }
        if (scam_is_open() && t - last_cam_stats >= 10000000u) {
            if (last_cam_stats)
                scam_log_stats();
            last_cam_stats = t;
        }
        int changed = gun_snapshot(&st);
        if (changed || t - last_pub >= HEARTBEAT_US) {
            st.seq = ++seq;
            publish(&st);
            last_pub = t;
        }
        if (seconds > 0 && t - start >= (uint64_t)seconds * 1000000u) {
            LOG("time limit of %d s reached", seconds);
            break;
        }
        usleep(LOOP_SLEEP_US);
    }
    scam_close("exit");
    gun_close("exit");
    if (U.exit)
        U.exit();
    LOG("reaperd exiting");
    notify("reaperd stopped");
    if (g_cmd >= 0)
        close(g_cmd);
    if (g_out >= 0)
        close(g_out);
    log_close();
    return 0;
}
