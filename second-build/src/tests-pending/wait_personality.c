/*
 * Linux personality test: waitpid().
 *
 *  - waitpid() on a pid that is not our child fails with ECHILD,
 *  - waitpid(..., WNOHANG) with no children returns 0 or fails with ECHILD,
 *  - a child that exits with 42 is reported through WEXITSTATUS.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <unistd.h>
#include <sys/wait.h>
#include <signal.h>
#include <errno.h>
#include <string.h>

#include <sel4test/test.h>

#define WAIT_EXIT_CODE  42
#define WAIT_NOT_CHILD  ((pid_t) 0x7fffffff)

static int
test_wait_personality(void)
{
    int status = 0;
    pid_t pid;
    pid_t ret;

    /* (1) A pid that is not our child: waitpid() fails with ECHILD. */
    errno = 0;
    ret = waitpid(WAIT_NOT_CHILD, &status, 0);
    test_assert(ret == -1 && errno == ECHILD);

    /* (2) No children: WNOHANG reports nothing ready (0) or ECHILD. */
    errno = 0;
    ret = waitpid(-1, &status, WNOHANG);
    test_assert(ret == 0 || (ret == -1 && errno == ECHILD));

    /* (3) A child that exits with 42 is reported through WEXITSTATUS. */
    pid = fork();
    if (pid == 0) {
        _exit(WAIT_EXIT_CODE);
    }
    test_assert(pid > 0 && waitpid(pid, &status, 0) == pid &&
                WIFEXITED(status) && WEXITSTATUS(status) == WAIT_EXIT_CODE);

    return sel4test_get_result();
}

DEFINE_TEST(wait_personality, "waitpid: ECHILD, WNOHANG and child exit status",
            test_wait_personality, true)
