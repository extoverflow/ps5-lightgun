/*
 * ps5-lightgun - libSceUsbd, loaded at run time from outside the title sandbox.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * libSceUsbd is libusb-1.0 with other names. Signatures follow the OpenOrbis
 * PS4 toolchain's include/orbis/Usbd.h; the dlopen route and the
 * (handle, interface) form of the kernel-driver calls follow the Buzz! bridge
 * (github.com/slashbot28/Buzz-USB-drivers-for-PS5 @ 4219a8f,
 * buzz_bridge/buzz_bridge.c:113-170), both GPL-compatible.
 */
#ifndef REAPERD_USBD_H
#define REAPERD_USBD_H

#include <stdint.h>

typedef struct usbd_device usbd_device;
typedef struct usbd_handle usbd_handle;

/* Same layout as libusb_device_descriptor (USB 2.0 table 9-8, packed by size). */
typedef struct {
    uint8_t bLength, bDescriptorType;
    uint16_t bcdUSB;
    uint8_t bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    uint16_t idVendor, idProduct, bcdDevice;
    uint8_t iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
} usbd_device_descriptor;

typedef struct {
    int (*init)(void);
    void (*exit)(void);
    long (*get_device_list)(usbd_device ***list);
    /* OpenOrbis declares one argument, libusb two; passing unref=1 is right for both. */
    void (*free_device_list)(usbd_device **list, int unref);
    int (*get_device_descriptor)(usbd_device *dev, usbd_device_descriptor *desc);
    uint8_t (*get_bus_number)(usbd_device *dev);
    uint8_t (*get_device_address)(usbd_device *dev);
    int (*open)(usbd_device *dev, usbd_handle **h);
    usbd_handle *(*open_vid_pid)(uint16_t vid, uint16_t pid);
    void (*close)(usbd_handle *h);
    int (*claim_interface)(usbd_handle *h, int iface);
    int (*release_interface)(usbd_handle *h, int iface);
    int (*kernel_driver_active)(usbd_handle *h, int iface);
    int (*detach_kernel_driver)(usbd_handle *h, int iface);
    int (*attach_kernel_driver)(usbd_handle *h, int iface);
    int (*control_transfer)(usbd_handle *h, uint8_t bmRequestType, uint8_t bRequest, uint16_t wValue,
                            uint16_t wIndex, unsigned char *data, uint16_t wLength, unsigned timeout);
    int (*interrupt_transfer)(usbd_handle *h, unsigned char ep, unsigned char *data, int length,
                              int *transferred, unsigned timeout);
    int (*bulk_transfer)(usbd_handle *h, unsigned char ep, unsigned char *data, int length,
                         int *transferred, unsigned timeout);
    /* async (libusb transfer API), optional */
    void *(*alloc_transfer)(int iso_packets);
    void (*free_transfer)(void *t);
    int (*submit_transfer)(void *t);
    void (*fill_bulk_transfer)(void *t, usbd_handle *h, unsigned char ep, unsigned char *buf, int len,
                               void (*cb)(void *t), void *user, unsigned timeout);
    int (*handle_events)(void *ctx);
} Usbd;

/* Start of libusb's struct libusb_transfer (the camera checks the layout at run time after a Fill call). */
typedef struct {
    usbd_handle *dev_handle;
    uint8_t flags;
    unsigned char endpoint, type;
    unsigned int timeout;
    int status, length, actual_length;
    void (*callback)(void *t);
    void *user_data;
    unsigned char *buffer;
    int num_iso_packets;
} UsbdXfer;

/* One thread running sceUsbdHandleEvents for the whole process (async transfers complete there).
 * Returns 0 when it runs. */
int usbd_events_start(void);

extern Usbd U;

/* Loads the module and resolves the symbols; 0 on success. */
int usbd_load(void);

/* Error values seen for a timed-out transfer (libusb -7, or Sony's 0x80240000 | 7). */
static inline int usbd_is_timeout(int r)
{
    return r == -7 || r == (int)0x80240007u;
}

#endif
