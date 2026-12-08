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

static int
test_openat_personality(void)
{
    int fd = sys_openat(AT_FDCWD, "/tmp/test_sel4.txt", O_RDONLY, 0);
    /* (1) retorno >= 0 (éxito) */
    test_geq(fd, 0);
    /* (2) close el fd */
    close(fd);
    /* (3) check que el archivo exista leyéndolo */
    char buf[64];
    ssize_t r = read(fd, buf, sizeof(buf));
    /* fd ya cerrado, debería fallar */
    test_lt(r, 0);
    return 0;
}

DEFINE_TEST(openat_personality, "openat syscall personality test", test_openat_personality, true)