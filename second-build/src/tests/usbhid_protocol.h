/*
 * Minimal USB HID protocol definitions for the userspace HID driver.
 *
 * Only what the skeleton needs: the class descriptor layout, the maximum
 * report size and the driver entry points.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef USBHID_PROTOCOL_H
#define USBHID_PROTOCOL_H

#include <sel4/sel4.h>
#include <vka/vka.h>
#include <vspace/vspace.h>

/* Largest HID input report the driver handles, in bytes. */
#define HID_REPORT_SIZE_MAX 64

/*
 * HID class-specific descriptor (USB HID 1.11, section 6.2.1).
 * bcdHID is little endian: [0] = low byte, [1] = high byte.
 */
struct usb_hid_descriptor {
    unsigned char bLength;
    unsigned char bDescriptorType;
    unsigned char bcdHID[2];
    unsigned char bCountryCode;
    unsigned char bNumDescriptors;
};

/*
 * Initialise the driver: keep @vka/@vspace, bind @irq_cap to a fresh
 * notification. Returns 0 on success, -1 on invalid arguments or failure.
 */
int usbhid_init(vka_t *vka, vspace_t *vspace, seL4_CPtr irq_cap);

/*
 * Parse a minimal boot-protocol keyboard report:
 *   report[0] = modifier bitmap, report[1] = keycode.
 * Returns report[1], or -1 if @report is NULL or @len < 2.
 */
int usbhid_parse_report(const unsigned char *report, int len);

#endif /* USBHID_PROTOCOL_H */
