/*
 * ps5-lightgun - libSceUsbd, loaded at run time from outside the title sandbox.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Module names and the dlopen route follow the Buzz! bridge
 * (github.com/slashbot28/Buzz-USB-drivers-for-PS5 @ 4219a8f,
 * buzz_bridge/buzz_bridge.c:136-170, GPL-3.0-or-later).
 */
#include "usbd.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stddef.h>

#include "log.h"

Usbd U;

int usbd_load(void)
{
    static const char *names[] = {"libSceUsbd.sprx", "/system/common/lib/libSceUsbd.sprx", NULL};
    void *m = NULL;
    for (int i = 0; names[i] && !m; i++)
        m = dlopen(names[i], RTLD_LAZY);
    if (!m) {
        LOG("usbd: dlopen(libSceUsbd.sprx) failed: %s", dlerror());
        return -1;
    }
#define SYM(field, name)                                                                          \
    do {                                                                                          \
        *(void **)(&U.field) = dlsym(m, name);                                                    \
        if (!U.field)                                                                             \
            LOG("usbd: missing %s", name);                                                        \
    } while (0)
    SYM(init, "sceUsbdInit");
    SYM(exit, "sceUsbdExit");
    SYM(get_device_list, "sceUsbdGetDeviceList");
    SYM(free_device_list, "sceUsbdFreeDeviceList");
    SYM(get_device_descriptor, "sceUsbdGetDeviceDescriptor");
    SYM(get_bus_number, "sceUsbdGetBusNumber");
    SYM(get_device_address, "sceUsbdGetDeviceAddress");
    SYM(open, "sceUsbdOpen");
    SYM(open_vid_pid, "sceUsbdOpenDeviceWithVidPid");
    SYM(close, "sceUsbdClose");
    SYM(claim_interface, "sceUsbdClaimInterface");
    SYM(release_interface, "sceUsbdReleaseInterface");
    SYM(kernel_driver_active, "sceUsbdKernelDriverActive");
    SYM(detach_kernel_driver, "sceUsbdDetachKernelDriver");
    SYM(attach_kernel_driver, "sceUsbdAttachKernelDriver");
    SYM(control_transfer, "sceUsbdControlTransfer");
    SYM(interrupt_transfer, "sceUsbdInterruptTransfer");
    SYM(bulk_transfer, "sceUsbdBulkTransfer");
    SYM(alloc_transfer, "sceUsbdAllocTransfer");
    SYM(free_transfer, "sceUsbdFreeTransfer");
    SYM(submit_transfer, "sceUsbdSubmitTransfer");
    SYM(fill_bulk_transfer, "sceUsbdFillBulkTransfer");
    SYM(handle_events, "sceUsbdHandleEvents");
#undef SYM
    if (!U.init || !U.get_device_list || !U.get_device_descriptor || !U.open || !U.close ||
        !U.claim_interface || !U.control_transfer || !U.interrupt_transfer) {
        LOG("usbd: required symbols missing");
        return -1;
    }
    int r = U.init();
    if (r != 0) {
        LOG("usbd: sceUsbdInit = 0x%08x", (unsigned)r);
        return -1;
    }
    LOG("usbd: libSceUsbd loaded and initialised");
    return 0;
}

static void *events_thread(void *arg)
{
    (void)arg;
    for (;;)
        U.handle_events(NULL);
    return NULL;
}

int usbd_events_start(void)
{
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static int started;
    pthread_mutex_lock(&mu);
    if (!started && U.handle_events) {
        pthread_t t;
        started = pthread_create(&t, NULL, events_thread, NULL) == 0;
        if (started)
            pthread_detach(t);
    }
    int r = started ? 0 : -1;
    pthread_mutex_unlock(&mu);
    return r;
}
