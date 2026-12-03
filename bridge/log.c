/*
 * ps5-lightgun - bridge logging: file, klog, and a TCP stream with replay.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Notification and klog declarations follow the Buzz! bridge
 * (github.com/slashbot28/Buzz-USB-drivers-for-PS5 @ 4219a8f,
 * buzz_bridge/buzz_bridge.c:68-110, GPL-3.0-or-later).
 */
#include "log.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

int sceKernelDebugOutText(int channel, const char *text);

typedef struct {
    char useless1[45];
    char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int device, notify_request_t *req, size_t size, int blocking);

#define RING_LINES 600
#define LINE_MAX_ 240
#define MAX_CLIENTS 4

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_file;
static char g_ring[RING_LINES][LINE_MAX_];
static unsigned g_ring_next, g_ring_count;
static int g_listen = -1;
static int g_clients[MAX_CLIENTS] = {-1, -1, -1, -1};
static uint64_t g_t0;

uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

void log_open(const char *path)
{
    g_t0 = now_us();
    g_file = fopen(path, "w");
}

void log_close(void)
{
    pthread_mutex_lock(&g_lock);
    if (g_file)
        fclose(g_file);
    g_file = NULL;
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (g_clients[i] >= 0) {
            close(g_clients[i]);
            g_clients[i] = -1;
        }
    if (g_listen >= 0)
        close(g_listen);
    g_listen = -1;
    pthread_mutex_unlock(&g_lock);
}

static void send_client(int slot, const char *s, size_t n)
{
    if (g_clients[slot] < 0)
        return;
    ssize_t w = send(g_clients[slot], s, n, 0);
    if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        close(g_clients[slot]);
        g_clients[slot] = -1;
    }
}

void logf_(const char *fmt, ...)
{
    char msg[LINE_MAX_ - 16];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    char line[LINE_MAX_];
    uint64_t t = now_us() - g_t0;
    int n = snprintf(line, sizeof(line), "%5u.%03u %s\n", (unsigned)(t / 1000000u),
                     (unsigned)(t / 1000u % 1000u), msg);
    if (n < 0)
        return;
    if ((size_t)n >= sizeof(line))
        n = sizeof(line) - 1;

    pthread_mutex_lock(&g_lock);
    sceKernelDebugOutText(0, line);
    if (g_file) {
        fputs(line, g_file);
        fflush(g_file);
    }
    memcpy(g_ring[g_ring_next], line, (size_t)n + 1);
    g_ring_next = (g_ring_next + 1) % RING_LINES;
    if (g_ring_count < RING_LINES)
        g_ring_count++;
    for (int i = 0; i < MAX_CLIENTS; i++)
        send_client(i, line, (size_t)n);
    pthread_mutex_unlock(&g_lock);
}

void log_hex(const char *prefix, const uint8_t *data, size_t len)
{
    char buf[3 * 64 + 1];
    for (size_t off = 0; off < len; off += 64) {
        size_t n = len - off < 64 ? len - off : 64;
        for (size_t i = 0; i < n; i++)
            snprintf(buf + 3 * i, 4, "%02x ", data[off + i]);
        buf[n ? 3 * n - 1 : 0] = '\0';
        LOG("%s[%03zu] %s", prefix, off, buf);
    }
}

int log_listen(int port)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
        return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(s, 4) < 0) {
        close(s);
        return -1;
    }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    g_listen = s;
    return 0;
}

void log_poll_accept(void)
{
    if (g_listen < 0)
        return;
    int c = accept(g_listen, NULL, NULL);
    if (c < 0)
        return;
    int one = 1;
    setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    pthread_mutex_lock(&g_lock);
    int slot = -1;
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (g_clients[i] < 0) {
            slot = i;
            break;
        }
    if (slot < 0) {
        pthread_mutex_unlock(&g_lock);
        close(c);
        return;
    }
    g_clients[slot] = c; /* blocking while the replay is sent */
    unsigned start = (g_ring_next + RING_LINES - g_ring_count) % RING_LINES;
    for (unsigned i = 0; i < g_ring_count && g_clients[slot] >= 0; i++) {
        const char *l = g_ring[(start + i) % RING_LINES];
        send_client(slot, l, strlen(l));
    }
    if (g_clients[slot] >= 0)
        fcntl(c, F_SETFL, fcntl(c, F_GETFL) | O_NONBLOCK);
    pthread_mutex_unlock(&g_lock);
}

void notify(const char *msg)
{
    notify_request_t req;
    memset(&req, 0, sizeof(req));
    snprintf(req.message, sizeof(req.message), "%s", msg);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}
