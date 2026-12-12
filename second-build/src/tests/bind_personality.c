/*
 * Bind personality test for seL4 Linux integration.
 *
 * Tests bind() on a Unix socket:
 * - binding to a fresh path succeeds
 * - binding the same socket to the same path again fails with EADDRINUSE
 * - binding with a NULL address fails with EFAULT
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <sys/socket.h>
#include <sys/un.h>
#include <poll.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>

#include <sel4test/test.h>
#include "posix_shim.h"

static int test_bind_personality(void)
{
    const char *path = "/tmp/sel4_bind_test.sock";
    struct sockaddr_un addr;
    int fd;
    int ret_first;
    int ret_dup;
    int err_dup;
    int ret_null;
    int err_null;

    fd = px_socket(AF_UNIX, SOCK_STREAM, 0);

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);

    ret_first = px_bind(fd, (struct sockaddr *)&addr, sizeof(addr));

    ret_dup = px_bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    err_dup = errno;

    ret_null = px_bind(fd, NULL, sizeof(addr));
    err_null = errno;

    /* (1) First bind to the path succeeds. */
    test_assert(ret_first == 0);

    /* (2) A duplicate bind to the same path fails with EADDRINUSE. */
    test_assert(ret_dup == -1 && err_dup == EADDRINUSE);

    /* (3) A bind with a NULL address fails with EFAULT. */
    test_assert(ret_null == -1 && err_null == EFAULT);

    px_close(fd);
    /* unlink not needed for in-memory shim */
    return sel4test_get_result();
}

DEFINE_TEST(bind_personality, "bind: AF_UNIX path, duplicate bind, NULL address",
            test_bind_personality, true)
