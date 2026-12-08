/*
 * Poll personality test for seL4 Linux integration.
 *
 * Tests poll() on a pipe:
 * - an empty pipe times out (return 0)
 * - one written byte makes POLLIN ready
 * - a closed descriptor is reported as POLLNVAL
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

static int test_poll_personality(void)
{
    int p[2];
    struct pollfd pfd;
    char byte = 'x';

    if (pipe(p) != 0) {
        return 1;
    }

    pfd.fd = p[0];
    pfd.events = POLLIN;
    pfd.revents = 0;

    /* (1) Empty pipe: poll() times out after 100 ms with return 0. */
    test_assert(poll(&pfd, 1, 100) == 0);

    /* (2) One byte available: poll() reports POLLIN. */
    if (write(p[1], &byte, 1) != 1) {
        return 1;
    }
    pfd.revents = 0;
    test_assert(poll(&pfd, 1, 100) == 1 && (pfd.revents & POLLIN));

    /* (3) Closed descriptor: poll() reports POLLNVAL. */
    close(p[0]);
    pfd.fd = p[0];
    pfd.revents = 0;
    test_assert(poll(&pfd, 1, 0) == 1 && (pfd.revents & POLLNVAL));

    close(p[1]);
    return sel4test_get_result();
}

DEFINE_TEST(poll_personality, "poll: empty pipe timeout, POLLIN, POLLNVAL",
            test_poll_personality, true)
