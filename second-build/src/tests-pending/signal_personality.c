/*
 * Linux personality test: signals.
 *
 *  - kill(getpid(), 0) succeeds (signal 0 only checks the process exists),
 *  - a child killed with SIGKILL is reported as WIFSIGNALED by waitpid(),
 *  - raise(SIGUSR1) runs the handler, which sets a volatile flag.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <unistd.h>
#include <sys/wait.h>
#include <signal.h>
#include <errno.h>
#include <string.h>

#include <sel4test/test.h>

static volatile sig_atomic_t usr1_flag;

static void
usr1_handler(int signo)
{
    (void) signo;
    usr1_flag = 1;
}

static int
test_signal_personality(void)
{
    struct sigaction sa;
    int fds[2];
    int status = 0;
    pid_t pid;
    char c;

    /* (1) Signal 0: the process exists, nothing is delivered. */
    test_eq(kill(getpid(), 0), 0);

    /* (2) SIGKILL cannot be caught: the child must die from it. */
    if (pipe(fds) != 0) {
        return 1;
    }
    pid = fork();
    if (pid == 0) {
        /* Wait until the parent has tried to kill us.  If kill() did not
         * work, closing the pipe wakes us up instead. */
        ssize_t n;
        close(fds[1]);
        n = read(fds[0], &c, 1);
        (void) n;
        _exit(0);
    }
    close(fds[0]);
    if (pid > 0) {
        kill(pid, SIGKILL);
    }
    close(fds[1]);
    test_assert(pid > 0 && waitpid(pid, &status, 0) == pid &&
                WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);

    /* (3) raise() runs the handler, which sets the flag. */
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = usr1_handler;
    sigemptyset(&sa.sa_mask);
    usr1_flag = 0;
    test_assert(sigaction(SIGUSR1, &sa, NULL) == 0 &&
                raise(SIGUSR1) == 0 && usr1_flag == 1);

    return sel4test_get_result();
}

DEFINE_TEST(signal_personality, "signal: kill, SIGKILL to a child and raise handler",
            test_signal_personality, true)
