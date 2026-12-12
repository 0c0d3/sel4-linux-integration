/*
 * Read personality test for seL4 Linux integration.
 *
 * Tests the read syscall:
 * - a read of 0 bytes returns 0
 * - a read with an invalid fd returns -1
 * - a read from a pipe with data returns the bytes written
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <errno.h>
#include <string.h>

#include <sel4test/test.h>
#include "../test.h"
#include "posix_shim.h"

static int
test_read_personality(void)
{
    int fds[2];
    char buf[16];
    const char msg[] = "hola";
    ssize_t n;

    if (px_pipe(fds) != 0) {
        test_assert(0);
        return sel4test_get_result();
    }

    /* (1) read de 0 bytes: retorna 0 */
    test_eq(sys_read(fds[0], buf, 0), 0);

    /* (2) read con fd inválido (-1): retorna -1 */
    test_eq(sys_read(-1, buf, sizeof(buf)), -1);

    /* (3) read de pipe con datos: retorna los bytes escritos */
    sys_write(fds[1], msg, sizeof(msg) - 1);
    n = sys_read(fds[0], buf, sizeof(buf));
    test_assert(n == (ssize_t)(sizeof(msg) - 1) && memcmp(buf, msg, n) == 0);

    px_close(fds[0]);
    px_close(fds[1]);
    return sel4test_get_result();
}

DEFINE_TEST(read_personality, "read: 0 bytes, invalid fd, pipe with data",
            test_read_personality, true)
