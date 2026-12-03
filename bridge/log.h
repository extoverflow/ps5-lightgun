/*
 * ps5-lightgun - bridge logging: file, klog, and a TCP stream with replay.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef REAPERD_LOG_H
#define REAPERD_LOG_H

#include <stddef.h>
#include <stdint.h>

#define REAPERD_DIR "/data/ps5-lightgun"

void log_open(const char *path);
void log_close(void);
void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define LOG(...) logf_(__VA_ARGS__)
void log_hex(const char *prefix, const uint8_t *data, size_t len);

/* TCP log stream: listen once, then poll from the main loop. New clients get
 * the last lines replayed, so a probe's start-up output is not missed. */
int log_listen(int port);
void log_poll_accept(void);

void notify(const char *msg);
uint64_t now_us(void);

#endif
