/*
 * epoll-like event multiplexing implemented in userspace on seL4 notifications.
 *
 * seL4 has no epoll.  What it does have is a notification object whose word is
 * the bitwise OR of the badges of every signal that arrived while no thread was
 * waiting.  A userspace epoll set is therefore:
 *
 *   - one notification (the "epoll notification") that the waiter polls/waits
 *     on,
 *   - an interest set of sources, each identified by one badge bit,
 *   - one badged capability per source: the route through which that source's
 *     events reach the epoll notification.
 *
 * epoll_add() mints a badged cap to the epoll notification and installs it as
 * the source's route; epoll_del() replaces it with a cap to the source's own
 * notification.  This models a real system handing a driver a badged
 * notification cap on registration and taking it back on removal: while a
 * source is not registered it physically cannot set a bit in the epoll
 * notification, so seL4_Poll() on it really returns an empty badge.
 *
 * Waiting is level-triggered: epoll_wait()/epoll_poll() accumulate pending
 * bits in a ready mask and keep reporting them until the caller drains them
 * with epoll_clear(), like Linux epoll in level-triggered mode.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <autoconf.h>
#include <sel4/sel4.h>
#include <vka/object.h>
#include <vka/capops.h>

#include "../helpers.h"

/* Number of event sources managed by the set (badges 1, 2, 4). */
#define EPOLL_MAX_SOURCES 3
#define SOURCE_BADGE(id) ((seL4_Word)1 << (id))

typedef struct {
    /* Notification the waiter blocks on; registered sources signal it. */
    seL4_CPtr ep_ntfn;
    /* Private notification of each source, used while it is not registered. */
    seL4_CPtr source_ntfn[EPOLL_MAX_SOURCES];
    /* Current route cap of each source (to ep_ntfn or to source_ntfn[id]). */
    cspacepath_t route[EPOLL_MAX_SOURCES];
    /* Bitmask of sources currently in the interest set. */
    seL4_Word registered;
    /* Level-triggered pending events that have not been drained yet. */
    seL4_Word ready;
} epoll_t;

/*
 * Point source @id's route at @ntfn.  The route slot always holds a valid cap,
 * so it is deleted before minting the new one.
 */
static int epoll_route(env_t env, epoll_t *ep, unsigned id, seL4_CPtr ntfn)
{
    cspacepath_t src;
    int error;

    vka_cspace_make_path(&env->vka, ntfn, &src);
    error = vka_cnode_delete(&ep->route[id]);
    if (error) {
        return error;
    }
    return vka_cnode_mint(&ep->route[id], &src, seL4_AllRights, SOURCE_BADGE(id));
}

static int epoll_setup(env_t env, epoll_t *ep)
{
    int error;

    ep->ep_ntfn = vka_alloc_notification_leaky(&env->vka);
    if (!ep->ep_ntfn) {
        return -1;
    }
    ep->registered = 0;
    ep->ready = 0;

    for (unsigned i = 0; i < EPOLL_MAX_SOURCES; i++) {
        ep->source_ntfn[i] = vka_alloc_notification_leaky(&env->vka);
        if (!ep->source_ntfn[i]) {
            return -1;
        }
        error = vka_cspace_alloc_path(&env->vka, &ep->route[i]);
        if (error) {
            return error;
        }
        /* Not registered yet: events stay on the source's own notification. */
        error = epoll_route(env, ep, i, ep->source_ntfn[i]);
        if (error) {
            return error;
        }
    }
    return 0;
}

static int epoll_add(env_t env, epoll_t *ep, unsigned id)
{
    int error;

    if (ep->registered & SOURCE_BADGE(id)) {
        return 0;
    }
    error = epoll_route(env, ep, id, ep->ep_ntfn);
    if (error) {
        return error;
    }
    ep->registered |= SOURCE_BADGE(id);
    return 0;
}

static int epoll_del(env_t env, epoll_t *ep, unsigned id)
{
    int error;

    if (!(ep->registered & SOURCE_BADGE(id))) {
        return 0;
    }
    error = epoll_route(env, ep, id, ep->source_ntfn[id]);
    if (error) {
        return error;
    }
    ep->registered &= ~SOURCE_BADGE(id);
    ep->ready &= ~SOURCE_BADGE(id);
    return 0;
}

/* Make source @id produce an event (what a driver/interrupt would do). */
static void epoll_fire(epoll_t *ep, unsigned id)
{
    seL4_Signal(ep->route[id].capPtr);
}

static seL4_Word epoll_collect(epoll_t *ep, seL4_Word badge)
{
    /* Only sources still in the interest set may become ready. */
    ep->ready |= badge & ep->registered;
    return ep->ready;
}

/* Non-blocking wait. */
static seL4_Word epoll_poll(epoll_t *ep)
{
    seL4_Word badge = 0;

    seL4_Poll(ep->ep_ntfn, &badge);
    return epoll_collect(ep, badge);
}

/* Blocking wait; returns immediately while there are undrained events. */
static seL4_Word epoll_wait(epoll_t *ep)
{
    seL4_Word badge = 0;

    if (ep->ready == 0) {
        seL4_Wait(ep->ep_ntfn, &badge);
    }
    return epoll_collect(ep, badge);
}

/* Drain the given events (level-triggered sources stay ready until drained). */
static void epoll_clear(epoll_t *ep, seL4_Word mask)
{
    ep->ready &= ~mask;
}

static int test_epoll_add_del_wait(env_t env)
{
    epoll_t ep;
    seL4_Word badge;

    /* Abort rather than continue with a half-initialised set. */
    test_assert(epoll_setup(env, &ep) == 0);

    /* Register sources 0 and 1, leave source 2 out of the set. */
    test_assert(epoll_add(env, &ep, 0) == 0);
    test_assert(epoll_add(env, &ep, 1) == 0);
    test_eq(ep.registered, SOURCE_BADGE(0) | SOURCE_BADGE(1));

    /* Firing the unregistered source must not wake the waiter ... */
    epoll_fire(&ep, 2);
    badge = 0xdeadbeef;
    seL4_Poll(ep.ep_ntfn, &badge);
    test_eq(badge, (seL4_Word)0);
    /* ... though the event did happen on the source's own notification. */
    seL4_Poll(ep.source_ntfn[2], &badge);
    test_eq(badge, SOURCE_BADGE(2));
    seL4_Poll(ep.source_ntfn[2], &badge);
    test_eq(badge, (seL4_Word)0);

    /* Fire both registered sources: a single wait returns both badges. */
    epoll_fire(&ep, 0);
    epoll_fire(&ep, 1);
    badge = epoll_wait(&ep);
    test_eq(badge, SOURCE_BADGE(0) | SOURCE_BADGE(1));

    /* Level-triggered: still ready with no new events until drained. */
    test_eq(epoll_poll(&ep), SOURCE_BADGE(0) | SOURCE_BADGE(1));
    epoll_clear(&ep, SOURCE_BADGE(0) | SOURCE_BADGE(1));
    test_eq(epoll_poll(&ep), (seL4_Word)0);

    /* Deleting source 0 must stop it from waking the waiter. */
    test_assert(epoll_del(env, &ep, 0) == 0);
    test_eq(ep.registered, SOURCE_BADGE(1));
    epoll_fire(&ep, 0);
    badge = 0xdeadbeef;
    seL4_Poll(ep.ep_ntfn, &badge);
    test_eq(badge, (seL4_Word)0);
    /* The event was routed back to the source's own notification. */
    seL4_Poll(ep.source_ntfn[0], &badge);
    test_eq(badge, SOURCE_BADGE(0));

    /* Source 1 is still registered and still wakes the waiter. */
    epoll_fire(&ep, 1);
    test_eq(epoll_wait(&ep), SOURCE_BADGE(1));

    /* Release the route caps we allocated. */
    for (unsigned i = 0; i < EPOLL_MAX_SOURCES; i++) {
        test_eq(vka_cnode_delete(&ep.route[i]), 0);
        vka_cspace_free(&env->vka, ep.route[i].capPtr);
    }

    return sel4test_get_result();
}
DEFINE_TEST(EPOLL0001,
            "epoll: add/del/wait, level-triggered multiplexing of three badge sources",
            test_epoll_add_del_wait, true)
