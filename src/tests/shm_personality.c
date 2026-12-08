/*
 * Linux-personality: POSIX shared memory (shm_open + mmap(MAP_SHARED))
 * between two *separate processes* on seL4.
 *
 * There is no kernel "shm object" here: the shared object is a frame cap.
 *   - shm_open()/fd       -> a frame cap in a CSpace (here: the parent's)
 *   - mmap(MAP_SHARED)    -> map that same frame cap in each process' VSpace
 *   - fork()              -> create_helper_process(), a child with its own
 *                            CSpace and VSpace (no Copy-on-Write, no threads)
 *   - close()/shm_unlink() -> cap deletion / process teardown
 *
 * The parent allocates one frame, writes a header into it, maps the very same
 * frame into the child process' VSpace with vspace_share_mem(), starts the
 * child, and the child (running in its own address space) reads the header,
 * writes a payload pattern and a checksum, and exits.  The parent then reads
 * the child's writes back through its own mapping and verifies them.
 *
 * This file is meant to live at:
 *   projects/sel4test/apps/sel4test-tests/src/tests/shm_test.c
 * (the suite's CMakeLists.txt GLOBs src/tests/*.c).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <autoconf.h>
#include <sel4/sel4.h>
#include <vka/object.h>
#include <vka/capops.h>
#include <vspace/vspace.h>
#include <string.h>
#include <stdint.h>

#include "../helpers.h"

/* Values exchanged through the shared page. */
#define SHM_MAGIC 0x53484d31u /* "SHM1" */
#define SHM_SEED  0x5a5a5a5au

/* Layout of the single shared page. */
typedef struct {
    /* parent -> child */
    volatile uint32_t magic;
    /* child -> parent */
    volatile uint32_t child_seen;
    volatile uint32_t child_sum;
    volatile unsigned char payload[256];
} shm_page_t;

_Static_assert(sizeof(shm_page_t) <= (1u << seL4_PageBits),
               "shared page layout must fit in one small page");

static unsigned char shm_pattern(size_t i)
{
    return (unsigned char)(SHM_SEED + i * 3u);
}

/*
 * Runs in the child process.  arg0 is the *child's* virtual address of the
 * shared frame (returned by vspace_share_mem), not the parent's address.
 * Plain word arguments are fine: start_helper() serialises them as strings
 * into the child's stack, so no parent pointer is ever dereferenced here.
 */
static int shm_child_writer(seL4_Word arg0, seL4_Word arg1, seL4_Word arg2, seL4_Word arg3)
{
    shm_page_t *shm = (shm_page_t *)(uintptr_t)arg0;
    uint32_t expected_magic = (uint32_t)arg1;
    size_t payload_len = (size_t)arg2;
    uint32_t sum = 0;

    (void)arg3;

    /* Read something the parent wrote before starting us: proves the frame
     * is shared, not copied. */
    if (shm->magic != expected_magic) {
        return 1;
    }
    shm->child_seen = shm->magic;

    /* Write a pattern the parent will read back. */
    if (payload_len > sizeof(shm->payload)) {
        payload_len = sizeof(shm->payload);
    }
    for (size_t i = 0; i < payload_len; i++) {
        unsigned char v = shm_pattern(i);
        shm->payload[i] = v;
        sum += v;
    }
    shm->child_sum = sum;

    return 0;
}

static int test_shm_two_processes(env_t env)
{
    helper_thread_t helper;
    shm_page_t *shm;
    void *parent_addr;
    void *child_addr;
    uint32_t expected_sum = 0;
    int status;

    /* 1. The "shm object": one frame mapped in the parent. */
    parent_addr = vspace_new_pages(&env->vspace, seL4_AllRights, 1, seL4_PageBits);
    test_assert(parent_addr != NULL);
    shm = (shm_page_t *)parent_addr;
    memset((void *)shm, 0, sizeof(*shm));
    shm->magic = SHM_MAGIC;

    /* 2. fork()-like: a real second process with its own CSpace/VSpace. */
    create_helper_process(env, &helper);

    /* 3. mmap(MAP_SHARED)-like: map the *same* frame in the child VSpace.
     *    The child gets its own virtual address for the same physical page. */
    child_addr = vspace_share_mem(&env->vspace, &helper.process.vspace, parent_addr,
                                  1, seL4_PageBits, seL4_AllRights, 1);
    test_assert(child_addr != NULL);
    /* Note: child_addr may legitimately equal parent_addr; the addresses are
     * in different VSpaces, so only the physical frame is shared. */

    /* 4. exec+run the child, passing only the child-side VA and plain data. */
    start_helper(env, &helper, shm_child_writer, (seL4_Word)(uintptr_t)child_addr,
                 (seL4_Word)SHM_MAGIC, (seL4_Word)sizeof(shm->payload), 0);

    /* 5. waitpid()-like: blocks until the child has finished its stores. */
    status = wait_for_helper(&helper);
    test_eq(status, 0);

    /* 6. The parent observes the child's writes through its own mapping. */
    test_eq(shm->child_seen, SHM_MAGIC);
    for (size_t i = 0; i < sizeof(shm->payload); i++) {
        expected_sum += shm_pattern(i);
    }
    test_eq(shm->child_sum, expected_sum);
    for (size_t i = 0; i < sizeof(shm->payload); i++) {
        test_eq(shm->payload[i], shm_pattern(i));
    }

    /* 7. Teardown.  The child VSpace mapping is removed when the process is
     *    destroyed.  VSPACE_PRESERVE intentionally leaves the frame and the
     *    cap copy made by vspace_share_mem allocated: sel4test runs once and
     *    the suite is leaky by design (see the other tests). */
    cleanup_helper(env, &helper);
    vspace_unmap_pages(&env->vspace, parent_addr, 1, seL4_PageBits, VSPACE_PRESERVE);

    return sel4test_get_result();
}
DEFINE_TEST(LSHM0001, "shm-like: one frame shared between two separate processes", test_shm_two_processes,
            true)
