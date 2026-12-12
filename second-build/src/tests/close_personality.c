/*
 * Close personality test for seL4 Linux integration (M0 shim).
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <autoconf.h>
#include <sel4/sel4.h>
#include <sel4test/test.h>
#include "../helpers.h"
#include "posix_shim.h"

static int test_close_personality(env_t env)
{
    (void)env;
    px_init();
    int fd = px_openat(AT_FDCWD, "/tmp/test_sel4.txt", O_RDONLY, 0);
    test_geq(fd, 0);
    test_eq(px_close(fd), 0);
    errno = 0;
    test_eq(px_close(fd), -1);
    test_eq(errno, EBADF);
    errno = 0;
    test_eq(px_close(-1), -1);
    test_eq(errno, EBADF);
    return sel4test_get_result();
}

DEFINE_TEST(CLOSE0001, "close: valid close then EBADF on double-close/invalid", test_close_personality, true)
