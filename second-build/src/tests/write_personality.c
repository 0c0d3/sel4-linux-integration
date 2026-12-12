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
test_write_personality(void)
{
    /* (1) retorno == 9 (escribió todos los bytes) */
    ssize_t r1 = px_write(1, "HOLA SEL4", 9);
    test_eq(r1, 9);
    /* (2) retorno == -1 cuando buffer es NULL */
    ssize_t r2 = px_write(1, NULL, 9);
    test_eq(r2, -1);
    /* (3) retorno < 0 para fd inválido */
    ssize_t r3 = px_write(999, "x", 1);
    test_lt(r3, 0);
    return 0;
}

DEFINE_TEST(write_personality, "write syscall personality test", test_write_personality, true)