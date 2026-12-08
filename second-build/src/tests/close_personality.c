/*
 * Close personality test for seL4 Linux integration.
 *
 * Tests the close syscall (number 3 in kernel 7.0.14 syscall table):
 * - close(fd) - close file descriptor
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <autoconf.h>
#include <sel4/sel4.h>
#include <sel4test/test.h>

#include "../helpers.h"

/* ------------------------------------------------------------------ */
/* close test parameters (kernel 7.0.14 syscall table)               */
/* ------------------------------------------------------------------ */
/* int close(int fd);                                                  */
/* EBADF    = -9  : fd is not a valid open file descriptor             */

/* ------------------------------------------------------------------ */
/* Test: close with valid file descriptor -> success                  */
/* ------------------------------------------------------------------ */
static int test_close_valid(env_t env)
{
    /* First open a file so we have a valid fd */
    const char *test_path = "/tmp/sel4test_close_valid";
    const int flags = 0o10000; /* O_RDONLY */
    const mode_t mode = 0644;

    long fd = syscall_openat(AT_FDCWD, test_path, flags, mode);
    test_assert(fd >= 0);

    /* Close the valid fd */
    long res = syscall_close((int)fd);

    /* Success: return value is 0 */
    test_assert(res == 0);

    return sel4test_get_result();
}

/* ------------------------------------------------------------------ */
/* Test: close with invalid file descriptor -> EBADF error           */
/* ------------------------------------------------------------------ */
static int test_close_invalid(env_t env)
{
    /* Close fd -1 which is never open */
    long res = syscall_close(-1);

    /* Error: return value is negative (ebadf) */
    test_assert(res < 0);
    test_error_eq((int)res, -EBADF);

    return sel4test_get_result();
}

/* ------------------------------------------------------------------ */
/* Test: close with zero (stdin) -> success                         */
/* ------------------------------------------------------------------ */
static int test_close_zero(env_t env)
{
    /* Close fd 0 (stdin) - should succeed even if stdin is special */
    long res = syscall_close(0);

    /* Return 0 indicates success (or implementation-specific) */
    test_assert(res == 0);

    return sel4test_get_result();
}

/* ------------------------------------------------------------------ */
/* Test: close with large/fd beyond page boundary                    */
/* ------------------------------------------------------------------ */
static int test_close_large_fd(env_t env)
{
    /* Use a very large fd number that exceeds typical limits */
    long fd = 0x10000; /* beyond typical fd range */
    long res = syscall_close(fd);

    /* Should return an error since fd is not valid */
    test_assert(res < 0);
    /* EBADF is expected for an invalid fd */
    test_error_eq((int)res, -EBADF);

    return sel4test_get_result();
}

/* ------------------------------------------------------------------ */
/* sel4test cases                                                       */
/* ------------------------------------------------------------------ */
DEFINE_TEST(CLOSE0001, "close: valid file descriptor closes successfully", test_close_valid, true)
DEFINE_TEST(CLOSE0002, "close: invalid fd returns EBADF", test_close_invalid, true)
DEFINE_TEST(CLOSE0003, "close: fd 0 (stdin) closes successfully", test_close_zero, true)
DEFINE_TEST(CLOSE0004, "close: large fd number returns EBADF", test_close_large_fd, true)