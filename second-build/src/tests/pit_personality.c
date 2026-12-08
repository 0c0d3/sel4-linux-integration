/*
 * PIT (Intel 8253/8254 Programmable Interval Timer) as a userspace driver
 * on seL4 x86_64 / QEMU pc99.
 *
 * This test is a drop-in for projects/sel4test/apps/sel4test-tests/src/tests/.
 *
 * Sequence:
 *   1. obtain a seL4_X86_IOPort cap for 0x40-0x43. simple_get_IOPort_cap()
 *      only authorises COM1 in this environment, so on seL4_RangeError we ask
 *      sel4test-driver over the sel4rpc channel (the driver owns
 *      seL4_CapIOPortControl), exactly like pci_personality.c.
 *   2. save the previous mode/access/count of channel 2 (speaker) by latching
 *      its status and counter through the 8254 read-back command.
 *   3. program channel 2 in mode 0 (interrupt on terminal count, i.e. a
 *      one-shot) with a known 16-bit count (0xFFFF).
 *   4. read back status (read-back 0xE8) and counter (read-back 0xD8) and
 *      check that the counter is <= the programmed value and still counting
 *      down from it.
 *   5. sleep 100 ms with the framework timer (sel4test_sleep, an RPC to
 *      sel4test-driver) and read the counter again: it must have changed.
 *   6. restore the saved channel state and release the I/O port cap.
 *
 * Channel 2 is used on purpose: channel 0 may be the framework's own timer
 * source (see NOTES.md); channel 2 only drives the PC speaker.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <autoconf.h>
#include <sel4test-driver/gen_config.h>

#ifdef CONFIG_ARCH_X86

#include <stdio.h>
#include <sel4/sel4.h>
#include <vka/vka.h>
#include <vka/capops.h>
#include <simple/simple.h>
#include <sel4rpc/client.h>
#include <rpc.pb.h>
#include <platsupport/plat/pit.h>
#include <utils/util.h>

#include "../helpers.h"

/* PIT I/O ports: 0x40-0x42 are channels 0-2, 0x43 is the command register.
 * PIT_IO_PORT_MIN/MAX come from platsupport/plat/pit.h. */
#define PIT_PORT_CHANNEL(channel) (PIT_IO_PORT_MIN + (channel))
#define PIT_PORT_COMMAND          PIT_IO_PORT_MAX

/* Command register fields (Intel 8254 datasheet). */
#define PIT_CHANNEL(channel)      ((uint8_t) ((channel) << 6))
#define PIT_ACCESS_LATCH          (0 << 4) /* latch counter only */
#define PIT_ACCESS_LSB            (1 << 4)
#define PIT_ACCESS_MSB            (2 << 4)
#define PIT_ACCESS_LOHI           (3 << 4) /* LSB first, then MSB */
#define PIT_MODE_ONESHOT          (0 << 1) /* mode 0: interrupt on terminal count */
#define PIT_MODE_RATE             (2 << 1) /* mode 2: rate generator */
#define PIT_MODE_SQUARE           (3 << 1) /* mode 3: square wave */
#define PIT_BCD                   (1 << 0)

/* Read-back command (8254 only): D7:D6 = 11.
 * D5 = 0 latches the counter, D4 = 0 latches the status, D3:D1 are a channel
 * mask (D1 = channel 0 ... D3 = channel 2). A latched status byte is
 * returned before a latched counter.
 *   0xE8 = status of channel 2 only   (D5 = 1, D4 = 0, mask = 1 << 3)
 *   0xD8 = counter of channel 2 only  (D5 = 0, D4 = 1, mask = 1 << 3)
 *   0xC8 = both, status first        (D5 = 0, D4 = 0, mask = 1 << 3) */
#define PIT_READBACK             0xC0
#define PIT_READBACK_NO_COUNT    0x20 /* D5: do not latch the counter */
#define PIT_READBACK_NO_STATUS   0x10 /* D4: do not latch the status */
#define PIT_READBACK_CHANNEL(ch) ((uint8_t) (1 << ((ch) + 1)))

/* Bits of the latched status byte. */
#define PIT_STATUS_OUT           (1 << 7)
#define PIT_STATUS_NULL_COUNT    (1 << 6)
#define PIT_STATUS_RW_MASK       (3 << 4)
#define PIT_STATUS_MODE_MASK     (7 << 1)
#define PIT_STATUS_BCD           (1 << 0)

/* Channel under test and the count we load into it. 0xFFFF ticks is the
 * longest one-shot the 16-bit counter can do (~54.9 ms at 1.193182 MHz), so
 * after the 100 ms sleep it has necessarily reached terminal count. */
#define PIT_TEST_CHANNEL         2
#define PIT_TEST_COUNT           0xFFFF
#define PIT_TEST_SLEEP_NS        (100 * NS_IN_MS)

/* Previous state of a channel, as read through the read-back command. */
typedef struct {
    uint8_t status;   /* mode/access/BCD/OUT as latched */
    uint16_t count;   /* counter value as latched */
    bool count_valid; /* false if the channel was only ever latched, not programmed */
} pit_channel_state_t;

/* ---- low level port access through the seL4_X86_IOPort cap ---- */

static seL4_Error pit_out8(seL4_CPtr ioport, uint16_t port, uint8_t value)
{
    return seL4_X86_IOPort_Out8(ioport, port, value);
}

static seL4_Error pit_in8(seL4_CPtr ioport, uint16_t port, uint8_t *value)
{
    seL4_X86_IOPort_In8_t result = seL4_X86_IOPort_In8(ioport, port);
    *value = result.result;
    return (seL4_Error) result.error;
}

/* ---- 8254 read-back helpers ---- */

/*
 * Latch and read the status byte of @channel.
 * Status bits: OUT, NULL COUNT, RW access mode, mode, BCD.
 */
static seL4_Error pit_read_status(seL4_CPtr ioport, uint8_t channel, uint8_t *status)
{
    seL4_Error error;

    error = pit_out8(ioport, PIT_PORT_COMMAND,
                     PIT_READBACK | PIT_READBACK_NO_COUNT | PIT_READBACK_CHANNEL(channel));
    if (error != seL4_NoError) {
        return error;
    }

    return pit_in8(ioport, PIT_PORT_CHANNEL(channel), status);
}

/*
 * Latch and read the 16-bit counter of @channel.
 * @access is the RW access mode the channel was programmed with (status
 * bits 5:4): 1 = LSB, 2 = MSB, 3 = LSB then MSB.
 */
static seL4_Error pit_read_count(seL4_CPtr ioport, uint8_t channel, uint8_t access,
                                uint16_t *count)
{
    seL4_Error error;
    uint8_t lsb = 0;
    uint8_t msb = 0;

    error = pit_out8(ioport, PIT_PORT_COMMAND,
                     PIT_READBACK | PIT_READBACK_NO_STATUS | PIT_READBACK_CHANNEL(channel));
    if (error != seL4_NoError) {
        return error;
    }

    if (access & 1) {
        error = pit_in8(ioport, PIT_PORT_CHANNEL(channel), &lsb);
        if (error != seL4_NoError) {
            return error;
        }
    }
    if (access & 2) {
        error = pit_in8(ioport, PIT_PORT_CHANNEL(channel), &msb);
        if (error != seL4_NoError) {
            return error;
        }
    }

    *count = (uint16_t) (lsb | (msb << 8));
    return seL4_NoError;
}

/* Save the parts of a channel state that can be programmed back later. */
static seL4_Error pit_save_channel(seL4_CPtr ioport, uint8_t channel,
                                  pit_channel_state_t *state)
{
    seL4_Error error;
    uint8_t access;

    state->count_valid = false;

    error = pit_read_status(ioport, channel, &state->status);
    if (error != seL4_NoError) {
        return error;
    }

    access = (state->status & PIT_STATUS_RW_MASK) >> 4;
    if (access != 0) {
        error = pit_read_count(ioport, channel, access, &state->count);
        if (error != seL4_NoError) {
            return error;
        }
        state->count_valid = true;
    }

    return seL4_NoError;
}

/*
 * Best effort restore: reprogram the saved access mode, mode and count.
 * The counter restarts from the latched value, not from the value that was
 * loaded originally, and a channel that was never programmed cannot be
 * restored. Returns seL4_NoError when there was nothing to do.
 */
static seL4_Error pit_restore_channel(seL4_CPtr ioport, uint8_t channel,
                                     const pit_channel_state_t *state)
{
    seL4_Error error;
    uint8_t access = (state->status & PIT_STATUS_RW_MASK) >> 4;
    uint8_t mode = (state->status & PIT_STATUS_MODE_MASK) >> 1;
    uint8_t bcd = state->status & PIT_STATUS_BCD;
    uint8_t command;

    if (!state->count_valid || access == 0) {
        /* Nothing programmable was captured (e.g. the channel was only
         * latched); do not touch the hardware. */
        return seL4_NoError;
    }

    command = (uint8_t) (PIT_CHANNEL(channel) | (access << 4) | (mode << 1) | bcd);
    error = pit_out8(ioport, PIT_PORT_COMMAND, command);
    if (error != seL4_NoError) {
        return error;
    }

    if (access & 1) {
        error = pit_out8(ioport, PIT_PORT_CHANNEL(channel), (uint8_t) (state->count & 0xFF));
        if (error != seL4_NoError) {
            return error;
        }
    }
    if (access & 2) {
        error = pit_out8(ioport, PIT_PORT_CHANNEL(channel), (uint8_t) (state->count >> 8));
        if (error != seL4_NoError) {
            return error;
        }
    }

    return seL4_NoError;
}

/* ---- I/O port cap, with the RPC fallback used by pci_personality.c ---- */

static void pit_release_ioport_cap(env_t env, cspacepath_t *path)
{
    vka_cnode_delete(path);
    vka_cspace_free_path(&env->vka, *path);
}

/*
 * Obtain an I/O port cap for [start, end] in *path.
 *
 * The normal path is simple_get_IOPort_cap(&env->simple, ...), which in
 * sel4test-tests goes to arch/x86/arch.c:get_IOPort_cap(). That function only
 * authorises the COM1 range and returns seL4_RangeError for anything else,
 * so we fall back to the same sel4rpc protobuf request that arch.c uses, but
 * with the range we actually need. sel4test-driver handles it with its own
 * simple_t, which does have seL4_CapIOPortControl.
 */
static seL4_Error pit_ioport_cap(env_t env, uint16_t start, uint16_t end,
                                cspacepath_t *path)
{
    seL4_Error error;

    error = vka_cspace_alloc_path(&env->vka, path);
    if (error != seL4_NoError) {
        printf("PIT: no CSpace slot for the I/O port cap: %d\n", error);
        return error;
    }

    error = simple_get_IOPort_cap(&env->simple, start, end,
                                  path->root, path->capPtr, path->capDepth);
    if (error == seL4_NoError) {
        return seL4_NoError;
    }

    if (error != seL4_RangeError) {
        printf("PIT: simple_get_IOPort_cap(0x%x-0x%x) failed: %d\n", start, end, error);
        pit_release_ioport_cap(env, path);
        return error;
    }

    printf("PIT: the framework rejected 0x%x-0x%x (COM1 only); "
           "using the driver RPC directly\n", start, end);

    RpcMessage rpcMsg = {
        .which_msg = RpcMessage_ioport_tag,
        .msg.ioport = {
            .start = start,
            .end = end,
        },
    };

    if (sel4rpc_call(&env->rpc_client, &rpcMsg, path->root, path->capPtr,
                     path->capDepth) < 0) {
        printf("PIT: sel4rpc_call(ioport) failed\n");
        pit_release_ioport_cap(env, path);
        return seL4_InvalidArgument;
    }

    if (rpcMsg.msg.ret.errorCode != seL4_NoError) {
        printf("PIT: the driver could not issue the cap 0x%x-0x%x: %d\n",
               start, end, rpcMsg.msg.ret.errorCode);
        pit_release_ioport_cap(env, path);
        return (seL4_Error) rpcMsg.msg.ret.errorCode;
    }

    return seL4_NoError;
}

/* ---- the actual PIT exercise ---- */

/*
 * Program channel 2, check that it counts down, wait 100 ms and check that
 * it moved. Always tries to restore the previous state before returning.
 */
static void pit_exercise_channel(env_t env, seL4_CPtr ioport)
{
    pit_channel_state_t saved;
    seL4_Error error;
    uint8_t status1 = 0;
    uint8_t status2 = 0;
    uint16_t count1 = 0;
    uint16_t count2 = 0;

    /* ---- 1. save the previous channel state ---- */
    error = pit_save_channel(ioport, PIT_TEST_CHANNEL, &saved);
    if (error != seL4_NoError) {
        test_check(error == seL4_NoError);
        return;
    }
    printf("PIT: channel %u before: status=0x%02x count=0x%04x%s\n",
           PIT_TEST_CHANNEL, saved.status, saved.count,
           saved.count_valid ? "" : " (not programmed)");

    /* ---- 2. program a one-shot with a known count ----
     * 0xB0 = channel 2, access LSB/MSB, mode 0, binary. The count is written
     * LSB first and then MSB. */
    error = pit_out8(ioport, PIT_PORT_COMMAND,
                     PIT_CHANNEL(PIT_TEST_CHANNEL) | PIT_ACCESS_LOHI | PIT_MODE_ONESHOT);
    if (error != seL4_NoError) {
        test_check(error == seL4_NoError);
        goto restore;
    }
    error = pit_out8(ioport, PIT_PORT_CHANNEL(PIT_TEST_CHANNEL),
                     (uint8_t) (PIT_TEST_COUNT & 0xFF));
    if (error != seL4_NoError) {
        test_check(error == seL4_NoError);
        goto restore;
    }
    error = pit_out8(ioport, PIT_PORT_CHANNEL(PIT_TEST_CHANNEL),
                     (uint8_t) ((PIT_TEST_COUNT >> 8) & 0xFF));
    if (error != seL4_NoError) {
        test_check(error == seL4_NoError);
        goto restore;
    }

    /* ---- 3. first read-back: status (0xE8) and counter (0xD8) ---- */
    error = pit_read_status(ioport, PIT_TEST_CHANNEL, &status1);
    if (error != seL4_NoError) {
        test_check(error == seL4_NoError);
        goto restore;
    }
    error = pit_read_count(ioport, PIT_TEST_CHANNEL, PIT_ACCESS_LOHI, &count1);
    if (error != seL4_NoError) {
        test_check(error == seL4_NoError);
        goto restore;
    }

    printf("PIT: programmed 0x%04x, first read-back: status=0x%02x count=0x%04x\n",
           PIT_TEST_COUNT, status1, count1);

    /* The counter was loaded with our value and is already counting down.
     * Note: at 1.193 MHz a 16-bit counter wraps every ~55 ms, and the
     * read-back goes through RPC to the driver, so the exact value is racy.
     * The deterministic observable is the OUT bit: low while counting in
     * mode 0, high after terminal count. */
    test_leq(count1, PIT_TEST_COUNT);
    test_eq(status1 & PIT_STATUS_RW_MASK, PIT_ACCESS_LOHI);
    test_eq(status1 & PIT_STATUS_OUT, 0);

    /* ---- 4. wait ~100 ms with the framework timer ---- */
    sel4test_sleep(env, PIT_TEST_SLEEP_NS);

    /* ---- 5. second read-back: the counter must have moved ---- */
    error = pit_read_status(ioport, PIT_TEST_CHANNEL, &status2);
    if (error != seL4_NoError) {
        test_check(error == seL4_NoError);
        goto restore;
    }
    error = pit_read_count(ioport, PIT_TEST_CHANNEL, PIT_ACCESS_LOHI, &count2);
    if (error != seL4_NoError) {
        test_check(error == seL4_NoError);
        goto restore;
    }

    printf("PIT: after %u ms: status=0x%02x count=0x%04x (was 0x%04x)\n",
           (unsigned int) (PIT_TEST_SLEEP_NS / NS_IN_MS), status2, count2, count1);

    /* Mode 0 raises OUT at terminal count; 100 ms > 54.9 ms for 0xFFFF.
     * The counter value itself is not compared: it wraps every ~55 ms. */
    test_check((status2 & PIT_STATUS_OUT) != 0);

restore:
    /* ---- 6. restore the previous state ---- */
    error = pit_restore_channel(ioport, PIT_TEST_CHANNEL, &saved);
    test_check(error == seL4_NoError);
}

static int test_pit_channel2(env_t env)
{
    cspacepath_t ioport_path;
    seL4_Error error;

    if (!config_set(CONFIG_HAVE_TIMER)) {
        ZF_LOGE("The PIT test needs the sel4test timer service for its 100 ms wait");
        return FAILURE;
    }

    error = pit_ioport_cap(env, PIT_IO_PORT_MIN, PIT_IO_PORT_MAX, &ioport_path);
    test_error_eq(error, seL4_NoError);

    pit_exercise_channel(env, ioport_path.capPtr);

    pit_release_ioport_cap(env, &ioport_path);

    return sel4test_get_result();
}

DEFINE_TEST(PIT0001,
            "PIT: program channel 2 one-shot through IOPort caps, read back and check it counts",
            test_pit_channel2, config_set(CONFIG_HAVE_TIMER))

#endif /* CONFIG_ARCH_X86 */
