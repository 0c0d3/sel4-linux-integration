/*
 * Socket personality test for seL4 Linux integration.
 *
 * Tests the socket syscalls:
 * - socket(AF_UNIX, SOCK_STREAM, 0) creates a valid descriptor
 * - socket() with an invalid domain fails with EAFNOSUPPORT
 * - socketpair() creates two valid descriptors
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

static int test_socket_personality(void)
{
    int fd;
    int sv[2];

    /* (1) A Unix stream socket is created successfully. */
    fd = px_socket(AF_UNIX, SOCK_STREAM, 0);
    test_assert(fd >= 0);

    /* (2) An invalid domain is rejected with EAFNOSUPPORT. */
    errno = 0;
    test_assert(px_socket(-1, SOCK_STREAM, 0) == -1 && errno == EAFNOSUPPORT);

    /* (3) socketpair() returns two valid descriptors. */
    test_assert(px_socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0 &&
                sv[0] >= 0 && sv[1] >= 0);

    px_close(sv[0]);
    px_close(sv[1]);
    px_close(fd);
    return sel4test_get_result();
}

DEFINE_TEST(socket_personality, "socket: AF_UNIX stream, invalid domain, socketpair",
            test_socket_personality, true)
