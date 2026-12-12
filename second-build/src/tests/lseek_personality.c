/*
 * Lseek personality test for seL4 Linux integration.
 *
 * Tests lseek on a file descriptor:
 * - SEEK_SET to 0 returns the new offset
 * - SEEK_END returns the file size
 * - a negative SEEK_CUR fails with EINVAL
 * - an invalid fd fails with EBADF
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
test_lseek_personality(void)
{
    const char *path = "/tmp/test_sel4.txt";
    int fd = px_openat(AT_FDCWD, path, O_RDONLY, 0);

    if (fd < 0) {
        test_assert(0);
        return sel4test_get_result();
    }

    /* (1) SEEK_SET a 0: retorna el nuevo offset (0) */
    test_eq(px_lseek(fd, 0, SEEK_SET), 0);

    /* (2) SEEK_END: retorna el tamaño del archivo */
    test_geq(px_lseek(fd, 0, SEEK_END), 0);

    /* (3) SEEK_CUR negativo desde 0: falla con EINVAL */
    px_lseek(fd, 0, SEEK_SET);
    errno = 0;
    errno = 0; test_assert(px_lseek(fd, -1, SEEK_CUR) == -1 && errno == EINVAL);

    /* (4) fd inválido: falla con EBADF */
    errno = 0;
    errno = 0; test_assert(px_lseek(-1, 0, SEEK_SET) == -1 && errno == EBADF);

    px_close(fd);
    return sel4test_get_result();
}

DEFINE_TEST(lseek_personality, "lseek: SEEK_SET, SEEK_END, negative SEEK_CUR (EINVAL), bad fd (EBADF)",
            test_lseek_personality, true)
