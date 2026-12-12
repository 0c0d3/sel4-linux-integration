/*
 * Stat personality test for seL4 Linux integration.
 *
 * Tests stat():
 * - stat("/") succeeds and reports a directory
 * - stat() of a missing path fails with ENOENT
 * - stat() with a NULL path fails with EFAULT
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
test_stat_personality(void)
{
    struct stat st;

    /* (1) stat de "/": éxito y st_mode es directorio */
    test_assert(px_stat("/", &st) == 0 && S_ISDIR(st.st_mode));

    /* (2) stat de ruta inexistente: ENOENT */
    errno = 0;
    test_assert(px_stat("/no_existe_sel4", &st) == -1 && errno == ENOENT);

    /* (3) stat con path NULL: EFAULT */
    errno = 0;
    test_assert(px_stat(NULL, &st) == -1 && errno == EFAULT);

    return sel4test_get_result();
}

DEFINE_TEST(stat_personality, "stat: root directory, missing path (ENOENT), NULL path (EFAULT)",
            test_stat_personality, true)
