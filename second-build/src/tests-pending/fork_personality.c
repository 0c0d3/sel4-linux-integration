/*
 * Linux personality test: fork() + pipe() + waitpid().
 *
 * The child checks that fork() returns 0, writes a message to a pipe and
 * exits.  The parent checks that fork() returned the child's pid (> 0),
 * reads the message back from the pipe and reaps the child with waitpid(),
 * verifying its exit code.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <unistd.h>
#include <sys/wait.h>
#include <signal.h>
#include <errno.h>
#include <string.h>

#include <sel4test/test.h>

#define FORK_MSG "fork"

static int
test_fork_personality(void)
{
    int fds[2];
    int status = 0;
    pid_t pid;
    ssize_t n;
    char buf[sizeof(FORK_MSG)] = { 0 };

    if (pipe(fds) != 0) {
        return 1;
    }

    pid = fork();
    if (pid == 0) {
        /* Child: fork() returns 0 here.  Write to the pipe and exit. */
        close(fds[0]);
        n = write(fds[1], FORK_MSG, sizeof(FORK_MSG) - 1);
        close(fds[1]);
        _exit((pid == 0 && n == (ssize_t)(sizeof(FORK_MSG) - 1)) ? 0 : 1);
    }

    /* (1) Parent: fork() returned the child's pid (> 0). */
    test_gt(pid, 0);
    close(fds[1]);

    /* (2) The child's message comes out of the read end of the pipe. */
    n = read(fds[0], buf, sizeof(buf));
    close(fds[0]);
    test_assert(n == (ssize_t)(sizeof(FORK_MSG) - 1) && memcmp(buf, FORK_MSG, n) == 0);

    /* (3) waitpid() reaps the child and reports a clean exit (code 0). */
    test_assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);

    return sel4test_get_result();
}

DEFINE_TEST(fork_personality, "fork: child writes to a pipe, parent waits for it",
            test_fork_personality, true)
