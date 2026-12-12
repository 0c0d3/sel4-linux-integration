/*
 * Copyright 2026, Data61, CSIRO (ABN 41 687 119 230)
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <sel4test/test.h>
#include "../test.h"
#include "posix_shim.h"

static int
test_openat_personality(void)
{
    px_init();
    int fd = px_openat(AT_FDCWD, "/tmp/test_sel4.txt", O_RDONLY, 0);
    /* (1) retorno >= 0 (éxito) */
    test_geq(fd, 0);
    /* (2) read devuelve contenido */
    char buf[64];
    ssize_t r = px_read(fd, buf, sizeof(buf));
    test_gt(r, 0);
    /* (3) close y luego read falla */
    px_close(fd);
    errno = 0;
    ssize_t r2 = px_read(fd, buf, sizeof(buf));
    test_lt(r2, 0);
    return 0;
}

DEFINE_TEST(openat_personality, "openat syscall personality test", test_openat_personality, true)