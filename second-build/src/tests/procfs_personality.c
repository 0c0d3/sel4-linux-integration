/*
 * Minimal /proc personality for seL4 Linux integration.
 *
 * The test runs a tiny userspace "procfs server" thread.  The server and the
 * test thread share one request/response block (a frame mapped in the VSpace
 * both threads run in) and synchronise through a seL4 endpoint: the test
 * fills in the path and offset, seL4_Call()s the endpoint, and the server
 * answers by running the matching read callback from procfs_vfs_bridge.c.
 *
 * Virtual files served:
 *   /proc/self/status  Name, State, Pid, PPid, Threads
 *   /proc/cpuinfo      processor 0, vendor_id (CPUID), model name, cpu MHz
 *   /proc/meminfo      MemTotal, MemFree
 *
 * No kernel change is involved: seL4 only provides the endpoint and the
 * frame; all procfs logic lives in userspace.  Read callbacks follow
 * read()/lseek() semantics: they copy at most max bytes starting at offset,
 * return 0 at end of file and -1 for an invalid offset.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include <sel4/sel4.h>
#include <vka/object.h>

#include <sel4test/test.h>
#include "../test.h"
#include "../helpers.h"

/* Upper bounds for the generated files; must match procfs_vfs_bridge.c. */
#define PROCFS_STATUS_MAX  512
#define PROCFS_CPUINFO_MAX 512
#define PROCFS_MEMINFO_MAX 256
#define PROCFS_BUF_MAX     512

/*
 * Documented guest constants.  They describe the synthetic machine this
 * personality presents; none of them is measured at runtime.
 */
#define PROCFS_CPU_MHZ      1000u            /* fixed synthetic CPU clock */
#define PROCFS_MEM_TOTAL_KB (512u * 1024u)   /* 512 MiB guest RAM */
#define PROCFS_MEM_FREE_KB  (384u * 1024u)   /* 384 MiB assumed free */

/*
 * VFS bridge implemented in procfs_vfs_bridge.c.  There is no shared header
 * in this minimal personality, so the type and the lookup entry point are
 * declared here (the definition in the bridge is identical).
 */
struct procfs_file {
    const char *path;
    int (*read)(char *buf, int max, int offset);
    int size;
};

extern const struct procfs_file *procfs_lookup(const char *path);

/* Read callbacks referenced by the bridge table. */
int procfs_read_status(char *buf, int max, int offset);
int procfs_read_cpuinfo(char *buf, int max, int offset);
int procfs_read_meminfo(char *buf, int max, int offset);

/*
 * Own process data reported in /proc/self/status.  The personality is the
 * only user process in the sel4test guest, so it describes itself as pid 1,
 * child of the root task (ppid 0), single threaded and running.  seL4 has no
 * Unix pid namespace: these are the personality's own values, not kernel
 * managed ids.
 */
struct proc_self {
    const char *name;
    char state;
    int pid;
    int ppid;
    int threads;
};

static const struct proc_self proc_self = {
    .name = "procfs",
    .state = 'R',   /* running */
    .pid = 1,
    .ppid = 0,      /* started by the seL4 root task */
    .threads = 1,
};

/*
 * Copy at most max bytes of text, starting at offset, into buf.
 * Returns the number of bytes copied, 0 at end of file, -1 on bad input.
 */
static int procfs_copy_out(char *buf, int max, int offset, const char *text, int len)
{
    int n;

    if (buf == NULL || max < 0 || offset < 0 || len < 0) {
        return -1;
    }
    if (offset >= len) {
        return 0;
    }
    n = len - offset;
    if (n > max) {
        n = max;
    }
    if (n > 0) {
        memcpy(buf, text + offset, (size_t)n);
    }
    return n;
}

static int procfs_clamp_len(int len, int cap)
{
    if (len < 0) {
        return -1;
    }
    return (len < cap) ? len : cap - 1;
}

/*
 * CPUID executed in seL4 userspace (the instruction is not privileged).
 * Leaf 0 returns the vendor string split across EBX, EDX and ECX.
 */
static void procfs_cpuid(uint32_t leaf, uint32_t *eax, uint32_t *ebx,
                         uint32_t *ecx, uint32_t *edx)
{
#if defined(__x86_64__) || defined(__i386__)
    __asm__ volatile("cpuid"
                     : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
                     : "a"(leaf), "c"(0));
#else
    *eax = 0;
    *ebx = 0;
    *ecx = 0;
    *edx = 0;
#endif
}

static void procfs_cpu_vendor(char vendor[13])
{
    uint32_t eax, ebx, ecx, edx;

    procfs_cpuid(0, &eax, &ebx, &ecx, &edx);
    memcpy(&vendor[0], &ebx, 4);
    memcpy(&vendor[4], &edx, 4);
    memcpy(&vendor[8], &ecx, 4);
    vendor[12] = '\0';

    if (vendor[0] == '\0') {
        strcpy(vendor, "unknown");
    }
}

int procfs_read_status(char *buf, int max, int offset)
{
    char text[PROCFS_STATUS_MAX];
    int len;

    len = snprintf(text, sizeof(text),
                   "Name:\t%s\n"
                   "State:\t%c\n"
                   "Pid:\t%d\n"
                   "PPid:\t%d\n"
                   "Threads:\t%d\n",
                   proc_self.name, proc_self.state, proc_self.pid,
                   proc_self.ppid, proc_self.threads);
    len = procfs_clamp_len(len, (int)sizeof(text));
    if (len < 0) {
        return -1;
    }
    return procfs_copy_out(buf, max, offset, text, len);
}

int procfs_read_cpuinfo(char *buf, int max, int offset)
{
    char text[PROCFS_CPUINFO_MAX];
    char vendor[13];
    int len;

    procfs_cpu_vendor(vendor);
    len = snprintf(text, sizeof(text),
                   "processor\t: 0\n"
                   "vendor_id\t: %s\n"
                   "model name\t: seL4 virtual CPU\n"
                   "cpu MHz\t\t: %u.000\n",
                   vendor, PROCFS_CPU_MHZ);
    len = procfs_clamp_len(len, (int)sizeof(text));
    if (len < 0) {
        return -1;
    }
    return procfs_copy_out(buf, max, offset, text, len);
}

int procfs_read_meminfo(char *buf, int max, int offset)
{
    char text[PROCFS_MEMINFO_MAX];
    int len;

    len = snprintf(text, sizeof(text),
                   "MemTotal:       %u kB\n"
                   "MemFree:        %u kB\n",
                   PROCFS_MEM_TOTAL_KB, PROCFS_MEM_FREE_KB);
    len = procfs_clamp_len(len, (int)sizeof(text));
    if (len < 0) {
        return -1;
    }
    return procfs_copy_out(buf, max, offset, text, len);
}

/*
 * Shared memory between the test thread and the procfs server thread.
 * The frame is mapped in the VSpace both threads run in; the endpoint is
 * only used for the request/reply handshake.
 */
typedef struct {
    const char *path;   /* request: virtual file to open */
    int offset;         /* request: read offset (lseek) */
    int len;            /* reply: bytes read, 0 at EOF, -1 on error */
    int stop;           /* request: ask the server to exit */
    char buf[PROCFS_BUF_MAX];
} procfs_request_t;

static int procfs_server(seL4_Word arg0, seL4_Word arg1, seL4_Word arg2, seL4_Word arg3)
{
    procfs_request_t *req = (procfs_request_t *)(uintptr_t)arg0;
    seL4_CPtr ep = (seL4_CPtr)arg1;
    seL4_Word badge;

    (void)arg2;
    (void)arg3;

    for (;;) {
        const struct procfs_file *file;

        seL4_Recv(ep, &badge);
        if (req->stop) {
            seL4_Reply(seL4_MessageInfo_new(0, 0, 0, 0));
            break;
        }

        file = procfs_lookup(req->path);
        if (file == NULL) {
            req->len = -1;
        } else {
            req->len = file->read(req->buf, (int)sizeof(req->buf), req->offset);
        }
        seL4_Reply(seL4_MessageInfo_new(0, 0, 0, 0));
    }
    return 0;
}

static int procfs_request(seL4_CPtr ep, procfs_request_t *req,
                          const char *path, int offset)
{
    req->path = path;
    req->offset = offset;
    req->len = -2;
    memset(req->buf, 0, sizeof(req->buf));
    (void)seL4_Call(ep, seL4_MessageInfo_new(0, 0, 0, 0));
    return req->len;
}

static int test_procfs_personality(env_t env)
{
    static const char *const paths[] = {
        "/proc/self/status",
        "/proc/cpuinfo",
        "/proc/meminfo",
    };
    procfs_request_t *req;
    helper_thread_t server;
    seL4_CPtr ep;
    char full[PROCFS_BUF_MAX];
    int full_len;
    int n;

    /* Shared memory: one frame in the VSpace shared by both threads. */
    req = vspace_new_pages(&env->vspace, seL4_AllRights, 1, seL4_PageBits);
    test_assert(req != NULL);
    memset(req, 0, sizeof(*req));

    /* Endpoint: the procfs server waits for requests on it. */
    ep = vka_alloc_endpoint_leaky(&env->vka);
    create_helper_thread(env, &server);
    start_helper(env, &server, procfs_server, (seL4_Word)(uintptr_t)req, ep, 0, 0);
    set_helper_priority(env, &server, env->priority);

    /* (1) Every virtual file can be opened (looked up) and read. */
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        test_assert(procfs_lookup(paths[i]) != NULL);
        test_assert(procfs_request(ep, req, paths[i], 0) > 0);
    }

    /* (2) The generated content contains the expected fields. */
    test_assert(procfs_request(ep, req, "/proc/self/status", 0) > 0);
    test_assert(strstr(req->buf, "Name:") != NULL);
    test_assert(strstr(req->buf, "State:") != NULL);
    test_assert(strstr(req->buf, "Pid:") != NULL);
    test_assert(strstr(req->buf, "PPid:") != NULL);
    test_assert(strstr(req->buf, "Threads:") != NULL);

    test_assert(procfs_request(ep, req, "/proc/cpuinfo", 0) > 0);
    test_assert(strstr(req->buf, "processor") != NULL);
    test_assert(strstr(req->buf, "vendor_id") != NULL);
    test_assert(strstr(req->buf, "model name") != NULL);
    test_assert(strstr(req->buf, "cpu MHz") != NULL);

    test_assert(procfs_request(ep, req, "/proc/meminfo", 0) > 0);
    test_assert(strstr(req->buf, "MemTotal:") != NULL);
    test_assert(strstr(req->buf, "MemFree:") != NULL);

    /* (3) offset/seek semantics: a read at offset N returns the tail of the
     *     file, and a read at (or past) end of file returns 0. */
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        full_len = procfs_request(ep, req, paths[i], 0);
        test_assert(full_len > 0 && full_len < (int)sizeof(full));
        memcpy(full, req->buf, (size_t)full_len);

        n = procfs_request(ep, req, paths[i], 5);
        test_eq(n, full_len - 5);
        test_assert(memcmp(req->buf, full + 5, (size_t)n) == 0);

        test_eq(procfs_request(ep, req, paths[i], full_len), 0);
        test_eq(procfs_request(ep, req, paths[i], -1), -1);
    }

    /* Stop the server and reclaim the helper. */
    req->stop = 1;
    (void)seL4_Call(ep, seL4_MessageInfo_new(0, 0, 0, 0));
    test_eq(wait_for_helper(&server), 0);
    cleanup_helper(env, &server);
    vspace_unmap_pages(&env->vspace, req, 1, seL4_PageBits, VSPACE_PRESERVE);

    return sel4test_get_result();
}
DEFINE_TEST(procfs_personality,
            "procfs: /proc/self/status, /proc/cpuinfo and /proc/meminfo over shared memory + endpoint",
            test_procfs_personality, true)
