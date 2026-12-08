/*
 * IRQ delivery to userspace seL4 -- COM1 (ISA IRQ 4) on QEMU pc99 / x86_64.
 *
 * This test is a drop-in for projects/sel4test/apps/sel4test-tests/src/tests/.
 *
 * Sequence:
 *   1. allocate a notification and mint two badged copies of it:
 *        - IRQ_BADGE     -> given to the IRQ handler
 *        - TIMEOUT_BADGE -> given to a helper thread, used as a logical timeout
 *   2. obtain an IRQ handler cap for COM1's IRQ line. The test process does
 *      not have seL4_CapIRQControl (see NOTES.md), so unless the environment
 *      provides it through env->simple we ask sel4test-driver over the
 *      sel4rpc channel (the driver owns the IRQControl cap).
 *   3. IRQHandler_SetNotification(irq, irq_ntfn)
 *   4. obtain the COM1 IOPort range (RPC to the driver) and enable the UART
 *      "transmitter holding register empty" interrupt. COM1 is idle at that
 *      point, so the UART immediately asserts IRQ 4.
 *   5. seL4_Wait() on the notification. A helper thread sleeps using the
 *      framework timer and signals TIMEOUT_BADGE if the IRQ never arrives,
 *      so the wait cannot block forever.
 *   6. read IIR (clears the UART interrupt), restore IER, Ack the IRQ and
 *      check the badge.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <autoconf.h>
#include <sel4test-driver/gen_config.h>

#ifdef CONFIG_ARCH_X86

#include <sel4/sel4.h>
#include <vka/object.h>
#include <vka/capops.h>
#include <simple/simple.h>
#include <sel4rpc/client.h>
#include <rpc.pb.h>
#include <platsupport/plat/serial.h>
#include <utils/util.h>

#include "../helpers.h"

/* Badges used to tell an IRQ from a timeout on the same notification. */
#define IRQ_BADGE               BIT(0)
#define TIMEOUT_BADGE           BIT(1)

/* If the IRQ has not arrived in this time, the helper wakes us up. */
#define IRQ_TEST_TIMEOUT_NS     (100 * NS_IN_MS)

/* QEMU pc99: COM1 is wired to IOAPIC 0, pin 4, edge triggered, active high. */
#define IRQ_TEST_IOAPIC         0
#define IRQ_TEST_PIN            SERIAL_CONSOLE_COM1_IRQ

/* 16550 register offsets from the COM1 base port. */
#define UART_IER                1
#define UART_IIR                2

#define UART_IER_THRE           0x02

static seL4_Error uart_in8(seL4_CPtr ioport, uint16_t port, uint8_t *value)
{
    seL4_X86_IOPort_In8_t result = seL4_X86_IOPort_In8(ioport, port);
    *value = result.result;
    return (seL4_Error) result.error;
}

static seL4_Error uart_out8(seL4_CPtr ioport, uint16_t port, uint8_t value)
{
    return seL4_X86_IOPort_Out8(ioport, port, value);
}

/*
 * Helper thread: use the framework timer (sel4test-driver) to sleep for the
 * timeout and then signal the test notification with TIMEOUT_BADGE.
 */
static int irq_timeout_helper(seL4_Word env_word, seL4_Word timeout_ntfn,
                              seL4_Word unused0, seL4_Word unused1)
{
    env_t env = (env_t) env_word;
    UNUSED seL4_Word u0 = unused0;
    UNUSED seL4_Word u1 = unused1;

    sel4test_sleep(env, IRQ_TEST_TIMEOUT_NS);
    seL4_Signal(timeout_ntfn);
    return 0;
}

/*
 * Get an IRQ handler cap for @irq.
 *
 * Preferred path: a real IRQControl cap reachable from env->simple (this is
 * what the driver itself uses). In the current sel4test-tests environment
 * simple_get_irq_ctrl() returns seL4_CapNull, so we fall back to the
 * sel4rpc IRQ allocator implemented by sel4test-driver.
 */
static seL4_Error get_irq_handler(env_t env, seL4_Word irq, cspacepath_t *path)
{
    int error = vka_cspace_alloc_path(&env->vka, path);
    if (error) {
        ZF_LOGE("Failed to allocate a cspace slot for the IRQ handler");
        return seL4_NotEnoughMemory;
    }

    seL4_CPtr irq_control = simple_get_irq_ctrl(&env->simple);
    if (irq_control != seL4_CapNull) {
#if defined(CONFIG_IRQ_PIC)
        return seL4_IRQControl_Get(irq_control, irq, path->root, path->capPtr,
                                  path->capDepth);
#elif defined(CONFIG_IRQ_IOAPIC)
        /*
         * The kernel treats the last argument as an IRQ *index* (it adds
         * irq_user_min and derives the IDT vector itself), so passing @irq
         * here yields vector irq + 32 for the handler bookkeeping while
         * pinning @irq on the IOAPIC.
         */
        return seL4_IRQControl_GetIOAPIC(irq_control, path->root, path->capPtr,
                                        path->capDepth, IRQ_TEST_IOAPIC,
                                        IRQ_TEST_PIN, 0, 0, irq);
#else
        return seL4_IllegalOperation;
#endif
    }

    ZF_LOGD("No IRQControl cap in this CSpace, asking sel4test-driver over RPC");

    RpcMessage msg = {
        .which_msg = RpcMessage_irq_tag,
        .msg.irq = {
            .which_type = IrqAllocMessage_simple_tag,
            .type.simple = {
                .setTrigger = false,
                .irq = irq,
                .trigger = 0,
            },
        },
    };

    if (sel4rpc_call(&env->rpc_client, &msg, path->root, path->capPtr,
                     path->capDepth) != 0) {
        return seL4_InvalidArgument;
    }

    return (seL4_Error) msg.msg.ret.errorCode;
}

static int test_irq_delivery(env_t env)
{
    int error;
    vka_object_t ntfn;
    cspacepath_t ntfn_path, irq_ntfn_path, timeout_ntfn_path, irq_path, io_path;
    helper_thread_t timeout_helper;
    seL4_Error err;
    seL4_Word badge = 0;
    uint8_t saved_ier = 0;
    uint8_t iir = 0;
    bool got_irq = false;

    if (!config_set(CONFIG_HAVE_TIMER)) {
        ZF_LOGE("This test needs the sel4test timer service for its timeout");
        return FAILURE;
    }

    /* ---- 1. notification with one badge per event source ---- */
    error = vka_alloc_notification(&env->vka, &ntfn);
    test_eq(error, 0);
    vka_cspace_make_path(&env->vka, ntfn.cptr, &ntfn_path);

    error = vka_cspace_alloc_path(&env->vka, &irq_ntfn_path);
    test_eq(error, 0);
    error = vka_cnode_mint(&irq_ntfn_path, &ntfn_path, seL4_AllRights, IRQ_BADGE);
    test_eq(error, 0);

    error = vka_cspace_alloc_path(&env->vka, &timeout_ntfn_path);
    test_eq(error, 0);
    error = vka_cnode_mint(&timeout_ntfn_path, &ntfn_path, seL4_AllRights,
                           TIMEOUT_BADGE);
    test_eq(error, 0);

    /* ---- 2. IRQ handler cap for COM1 ---- */
    err = get_irq_handler(env, SERIAL_CONSOLE_COM1_IRQ, &irq_path);
    test_error_eq(err, seL4_NoError);

    /* ---- 3. bind the IRQ to the notification ---- */
    err = seL4_IRQHandler_SetNotification(irq_path.capPtr, irq_ntfn_path.capPtr);
    test_error_eq(err, seL4_NoError);

    /* Make sure the line is unmasked before the UART can assert it. */
    err = seL4_IRQHandler_Ack(irq_path.capPtr);
    test_error_eq(err, seL4_NoError);

    /* ---- 4. COM1 IOPort range and UART interrupt enable ---- */
    error = vka_cspace_alloc_path(&env->vka, &io_path);
    test_eq(error, 0);
    err = simple_get_IOPort_cap(&env->simple, SERIAL_CONSOLE_COM1_PORT,
                               SERIAL_CONSOLE_COM1_PORT_END, io_path.root,
                               io_path.capPtr, io_path.capDepth);
    test_error_eq(err, seL4_NoError);

    err = uart_in8(io_path.capPtr, SERIAL_CONSOLE_COM1_PORT + UART_IER,
                   &saved_ier);
    test_eq(err, seL4_NoError);

    /* THRE is asserted while the transmitter is idle: enabling it raises
     * IRQ 4 immediately, without needing a byte on the wire. */
    err = uart_out8(io_path.capPtr, SERIAL_CONSOLE_COM1_PORT + UART_IER,
                    UART_IER_THRE);
    test_eq(err, seL4_NoError);

    /* ---- 5. wait for the IRQ with a logical timeout ---- */
    create_helper_thread(env, &timeout_helper);
    start_helper(env, &timeout_helper, (helper_fn_t) irq_timeout_helper,
                 (seL4_Word) env, (seL4_Word) timeout_ntfn_path.capPtr, 0, 0);

    seL4_Wait(ntfn.cptr, &badge);

    /* ---- 6. quiesce the UART, ack and check the badge ---- */
    /* Restore IER first so that the UART deasserts its IRQ line, then read
     * IIR to clear the pending THRE condition. */
    err = uart_out8(io_path.capPtr, SERIAL_CONSOLE_COM1_PORT + UART_IER,
                    saved_ier);
    test_eq(err, seL4_NoError);
    err = uart_in8(io_path.capPtr, SERIAL_CONSOLE_COM1_PORT + UART_IIR, &iir);
    test_eq(err, seL4_NoError);

    err = seL4_IRQHandler_Ack(irq_path.capPtr);
    test_error_eq(err, seL4_NoError);

    if (badge & IRQ_BADGE) {
        got_irq = true;
    } else {
        ZF_LOGE("Timed out waiting for IRQ %d (badge 0x%lx)",
                SERIAL_CONSOLE_COM1_IRQ, (unsigned long) badge);
    }

    /* The timeout helper always finishes (at worst after the full timeout). */
    wait_for_helper(&timeout_helper);
    cleanup_helper(env, &timeout_helper);

    vka_free_object(&env->vka, &ntfn);

    test_assert(got_irq);

    return sel4test_get_result();
}

DEFINE_TEST(IRQ0001,
            "COM1 IRQ 4 is delivered to a userspace notification, acked and badged",
            test_irq_delivery, config_set(CONFIG_HAVE_TIMER))

#endif /* CONFIG_ARCH_X86 */
