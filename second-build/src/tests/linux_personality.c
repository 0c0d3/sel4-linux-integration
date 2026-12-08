/*
 * Linux-personality primitives implemented on top of seL4 userspace mechanisms.
 *
 * These tests show how the services that Linux provides in the kernel
 * (mmap, pipe, socket) can be built as userspace mechanisms on seL4 while the
 * verified microkernel stays untouched.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <autoconf.h>
#include <sel4/sel4.h>
#include <vka/object.h>
#include <vka/capops.h>
#include <vspace/vspace.h>
#include <string.h>

#include "../helpers.h"

/* ------------------------------------------------------------------ */
/* mmap-like: map a page into the vspace, use it, unmap it.            */
/* ------------------------------------------------------------------ */
static int test_mmap_like(env_t env)
{
    const int n = 4096;
    volatile unsigned char *p;

    void *addr = vspace_new_pages(&env->vspace, seL4_AllRights, 1, seL4_PageBits);
    test_assert(addr != NULL);
    p = (volatile unsigned char *)addr;

    for (int i = 0; i < n; i++) {
        p[i] = (unsigned char)(i & 0xff);
    }
    for (int i = 0; i < n; i++) {
        test_eq(p[i], (unsigned char)(i & 0xff));
    }

    vspace_unmap_pages(&env->vspace, addr, 1, seL4_PageBits, NULL);
    return sel4test_get_result();
}
DEFINE_TEST(LMMAP0001, "mmap-like: map, access and unmap a page", test_mmap_like, true)

/* ------------------------------------------------------------------ */
/* pipe-like: shared memory + two notifications (data / ack).         */
/* ------------------------------------------------------------------ */
typedef struct {
    seL4_CPtr data_ready;
    seL4_CPtr data_acked;
    volatile int len;
    char buf[64];
} pipe_t;

static int pipe_reader(seL4_Word arg0, seL4_Word arg1, seL4_Word arg2, seL4_Word arg3)
{
    pipe_t *pipe = (pipe_t *)arg0;
    seL4_Word badge;

    seL4_Wait(pipe->data_ready, &badge);
    pipe->len = (int)strlen(pipe->buf);
    seL4_Signal(pipe->data_acked);
    return 0;
}

static int test_pipe_like(env_t env)
{
    pipe_t pipe;
    helper_thread_t thread;
    seL4_Word badge;

    memset(&pipe, 0, sizeof(pipe));
    pipe.data_ready = vka_alloc_notification_leaky(&env->vka);
    pipe.data_acked = vka_alloc_notification_leaky(&env->vka);

    create_helper_thread(env, &thread);
    start_helper(env, &thread, pipe_reader, (seL4_Word)&pipe, 0, 0, 0);
    set_helper_priority(env, &thread, env->priority);

    strcpy(pipe.buf, "hola seL4");
    seL4_Signal(pipe.data_ready);
    seL4_Wait(pipe.data_acked, &badge);

    test_eq(pipe.len, (int)strlen("hola seL4"));

    wait_for_helper(&thread);
    cleanup_helper(env, &thread);
    return sel4test_get_result();
}
DEFINE_TEST(LPIPE0001, "pipe-like: shared memory + notification handshake", test_pipe_like, true)

/* ------------------------------------------------------------------ */
/* socket-like: endpoint request/response with message registers.     */
/* ------------------------------------------------------------------ */
static int echo_server(seL4_Word arg0, seL4_Word arg1, seL4_Word arg2, seL4_Word arg3)
{
    seL4_CPtr ep = (seL4_CPtr)arg0;
    seL4_Word badge;
    seL4_MessageInfo_t info;

    info = seL4_Recv(ep, &badge);
    seL4_Word value = seL4_GetMR(0);
    seL4_SetMR(0, value + 1);
    info = seL4_MessageInfo_new(0, 0, 0, 1);
    seL4_Reply(info);
    return 0;
}

static int test_socket_like(env_t env)
{
    helper_thread_t thread;
    seL4_CPtr ep = vka_alloc_endpoint_leaky(&env->vka);
    seL4_MessageInfo_t info;

    create_helper_thread(env, &thread);
    start_helper(env, &thread, echo_server, ep, 0, 0, 0);
    set_helper_priority(env, &thread, env->priority);

    seL4_SetMR(0, 41);
    info = seL4_MessageInfo_new(0, 0, 0, 1);
    info = seL4_Call(ep, info);
    test_eq(seL4_MessageInfo_get_length(info), (seL4_Word)1);
    test_eq(seL4_GetMR(0), (seL4_Word)42);

    wait_for_helper(&thread);
    cleanup_helper(env, &thread);
    return sel4test_get_result();
}
DEFINE_TEST(LSOCK0001, "socket-like: endpoint request/response", test_socket_like, true)

/* ------------------------------------------------------------------ */
/* socketpair-like: bidirectional channel with two endpoints.         */
/* ------------------------------------------------------------------ */
typedef struct {
    seL4_CPtr in;
    seL4_CPtr out;
} sp_t;

static int sp_peer(seL4_Word arg0, seL4_Word arg1, seL4_Word arg2, seL4_Word arg3)
{
    sp_t *sp = (sp_t *)arg0;
    seL4_Word badge;
    seL4_MessageInfo_t info;

    info = seL4_Recv(sp->in, &badge);
    seL4_Word v = seL4_GetMR(0);
    seL4_SetMR(0, v + 100);
    info = seL4_MessageInfo_new(0, 0, 0, 1);
    seL4_Send(sp->out, info);

    info = seL4_Recv(sp->in, &badge);
    seL4_SetMR(1, seL4_GetMR(0) * 2);
    info = seL4_MessageInfo_new(0, 0, 0, 2);
    seL4_Send(sp->out, info);
    return 0;
}

static int test_socketpair_like(env_t env)
{
    sp_t sp;
    helper_thread_t thread;
    seL4_MessageInfo_t info;
    seL4_Word badge;

    sp.in = vka_alloc_endpoint_leaky(&env->vka);
    sp.out = vka_alloc_endpoint_leaky(&env->vka);

    create_helper_thread(env, &thread);
    start_helper(env, &thread, sp_peer, (seL4_Word)&sp, 0, 0, 0);
    set_helper_priority(env, &thread, env->priority);

    seL4_SetMR(0, 1);
    info = seL4_MessageInfo_new(0, 0, 0, 1);
    seL4_Send(sp.in, info);
    info = seL4_Recv(sp.out, &badge);
    test_eq(seL4_MessageInfo_get_length(info), (seL4_Word)1);
    test_eq(seL4_GetMR(0), (seL4_Word)101);

    seL4_SetMR(0, 7);
    info = seL4_MessageInfo_new(0, 0, 0, 1);
    seL4_Send(sp.in, info);
    info = seL4_Recv(sp.out, &badge);
    test_eq(seL4_MessageInfo_get_length(info), (seL4_Word)2);
    test_eq(seL4_GetMR(1), (seL4_Word)14);

    wait_for_helper(&thread);
    cleanup_helper(env, &thread);
    return sel4test_get_result();
}
DEFINE_TEST(LSKTP0001, "socketpair-like: bidirectional endpoint channel", test_socketpair_like, true)

/* ------------------------------------------------------------------ */
/* fork/exec + waitpid-like: a real separate process, ELF loaded,      */
/* with its own CSpace/VSpace, returns an exit status.                  */
/* ------------------------------------------------------------------ */
static int child_exec(seL4_Word a, seL4_Word b, seL4_Word c, seL4_Word d)
{
    return (int)(a + b);
}

static int test_process_like(env_t env)
{
    helper_thread_t thread;

    create_helper_process(env, &thread);
    start_helper(env, &thread, child_exec, 20, 22, 0, 0);
    int status = wait_for_helper(&thread);
    test_eq(status, 42);
    cleanup_helper(env, &thread);
    return sel4test_get_result();
}
DEFINE_TEST(LPROC0001, "fork/exec+wait-like: child process exit status", test_process_like, true)

/* ------------------------------------------------------------------ */
/* epoll-like: multiplex several event sources on one endpoint,       */
/* dispatching by badge.                                               */
/* ------------------------------------------------------------------ */
static int ep_source(seL4_Word cap, seL4_Word val, seL4_Word c, seL4_Word d)
{
    seL4_SetMR(0, val);
    seL4_MessageInfo_t info = seL4_MessageInfo_new(0, 0, 0, 1);
    seL4_Send((seL4_CPtr)cap, info);
    return 0;
}

static int test_epoll_like(env_t env)
{
    seL4_CPtr ep = vka_alloc_endpoint_leaky(&env->vka);
    cspacepath_t ep_path;
    vka_cspace_make_path(&env->vka, ep, &ep_path);

    cspacepath_t badged[2];
    for (int i = 0; i < 2; i++) {
        test_eq(vka_cspace_alloc_path(&env->vka, &badged[i]), 0);
        test_eq(vka_cnode_mint(&badged[i], &ep_path, seL4_AllRights, i + 1), 0);
    }

    helper_thread_t t1, t2;
    create_helper_thread(env, &t1);
    create_helper_thread(env, &t2);
    start_helper(env, &t1, ep_source, badged[0].capPtr, 0x111, 0, 0);
    start_helper(env, &t2, ep_source, badged[1].capPtr, 0x222, 0, 0);
    set_helper_priority(env, &t1, env->priority);
    set_helper_priority(env, &t2, env->priority);

    int seen = 0;
    for (int i = 0; i < 2; i++) {
        seL4_Word badge;
        seL4_MessageInfo_t info = seL4_Recv(ep, &badge);
        test_eq(seL4_MessageInfo_get_length(info), (seL4_Word)1);
        if (badge == 1) {
            test_eq(seL4_GetMR(0), (seL4_Word)0x111);
            seen |= 1;
        } else if (badge == 2) {
            test_eq(seL4_GetMR(0), (seL4_Word)0x222);
            seen |= 2;
        } else {
            test_assert(badge == 1 || badge == 2);
        }
    }
    test_eq(seen, 3);

    wait_for_helper(&t1);
    cleanup_helper(env, &t1);
    wait_for_helper(&t2);
    cleanup_helper(env, &t2);
    return sel4test_get_result();
}
DEFINE_TEST(LEPOL0001, "epoll-like: multiplex two event sources on one endpoint", test_epoll_like, true)
