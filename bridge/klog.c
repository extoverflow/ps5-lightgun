/* SPDX-License-Identifier: GPL-3.0-or-later
 * reaperd - copies the kernel log (/dev/klog) to REAPERD_DIR/klog.log so title start-up failures
 * (unresolved imports, crashes) can be read over FTP. Only one reader of /dev/klog can exist; if
 * another klog server holds it, the open fails and this does nothing. */
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

#include "klog.h"
#include "log.h"

static void *klog_main(void *arg)
{
    (void)arg;
    int in = -1;
    for (int i = 0; i < 40 && in < 0; i++) { /* the copy being replaced may still hold it for a moment */
        in = open("/dev/klog", O_RDONLY);
        if (in < 0)
            usleep(250000);
    }
    if (in < 0) {
        LOG("klog: /dev/klog not readable (another reader?)");
        return NULL;
    }
    int out = open(REAPERD_DIR "/klog.log", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (out < 0) {
        LOG("klog: cannot create " REAPERD_DIR "/klog.log");
        close(in);
        return NULL;
    }
    LOG("klog: copying /dev/klog to " REAPERD_DIR "/klog.log");
    char buf[4096];
    long total = 0;
    for (;;) {
        ssize_t n = read(in, buf, sizeof(buf));
        if (n <= 0) {
            usleep(100000);
            continue;
        }
        if (total > 8L * 1024 * 1024) { /* keep it bounded: start over at 8 MiB */
            ftruncate(out, 0);
            lseek(out, 0, SEEK_SET);
            total = 0;
        }
        if (write(out, buf, (size_t)n) > 0)
            total += n;
    }
    return NULL;
}

void klog_start(void)
{
    pthread_t t;
    if (pthread_create(&t, NULL, klog_main, NULL) == 0)
        pthread_detach(t);
}
