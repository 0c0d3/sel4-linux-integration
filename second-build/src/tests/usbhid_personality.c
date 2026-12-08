/*
 * USB HID driver skeleton in userspace for seL4.
 *
 * Covers the first layer of a HID driver:
 *   - state kept in userspace (vka, vspace, IRQ cap),
 *   - IRQ delivery: a notification is bound to the IRQ handler cap,
 *   - parsing of a minimal boot-protocol keyboard report.
 *
 * No USB host controller is touched: enumeration and transfers would sit
 * below this skeleton (for example on a PCI personality like
 * nic_personality.c).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stddef.h>

#include <sel4test/test.h>
#include "../test.h"

#include <sel4/sel4.h>
#include <vka/object.h>
#include <vka/vka.h>
#include <vspace/vspace.h>

#include "usbhid_protocol.h"

struct usbhid_state {
    vka_t *vka;
    vspace_t *vspace;
    seL4_CPtr irq_cap;
    int initialized;
    int reports;
};

static struct usbhid_state usbhid;

int usbhid_init(vka_t *vka, vspace_t *vspace, seL4_CPtr irq_cap)
{
    seL4_CPtr ntfn;
    seL4_Error err;

    if (vka == NULL || vspace == NULL) {
        return -1;
    }

    usbhid.vka = vka;
    usbhid.vspace = vspace;
    usbhid.irq_cap = irq_cap;
    usbhid.initialized = 0;
    usbhid.reports = 0;

    /* Without a real IRQ handler cap there is nothing to bind. */
    if (irq_cap == seL4_CapNull) {
        return -1;
    }

    /*
     * usbhid_state only tracks the IRQ cap, so the notification is allocated
     * "leaky": its cap must stay alive while the IRQ handler references it.
     */
    ntfn = vka_alloc_notification_leaky(vka);
    if (ntfn == seL4_CapNull) {
        return -1;
    }

    err = seL4_IRQHandler_SetNotification(irq_cap, ntfn);
    if (err != seL4_NoError) {
        return -1;
    }

    usbhid.initialized = 1;
    return 0;
}

int usbhid_parse_report(const unsigned char *report, int len)
{
    if (report == NULL || len < 2) {
        return -1;
    }

    if (usbhid.initialized) {
        usbhid.reports++;
    }

    /* Minimal boot keyboard report: byte 0 modifiers, byte 1 keycode. */
    return report[1];
}

static int test_usbhid_personality(env_t env)
{
    /* No modifiers, keycode 0x04 ("a" in the HID usage table). */
    unsigned char report[2] = { 0x00, 0x04 };

    /* (1) an invalid IRQ cap must make init fail. */
    test_eq(usbhid_init(&env->vka, &env->vspace, seL4_CapNull), -1);

    /* (2) a two-byte report yields the keycode stored in byte 1. */
    test_eq(usbhid_parse_report(report, (int) sizeof(report)), 0x04);

    /* (3) an empty report cannot contain a keycode. */
    test_eq(usbhid_parse_report(report, 0), -1);

    return sel4test_get_result();
}

DEFINE_TEST(usbhid_personality,
            "USB HID: invalid IRQ cap rejected, minimal report parsing",
            test_usbhid_personality, true)
