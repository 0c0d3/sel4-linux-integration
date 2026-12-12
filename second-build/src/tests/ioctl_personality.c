/*
 * Generic ioctl dispatcher for the seL4 Linux personality.
 *
 * personality_ioctl() dispatches a request code to the matching handler:
 * - TIOCGWINSZ: reports a fixed 80x25 terminal size
 * - FIONREAD: reports the bytes pending on a pipe
 * - TCGETS: reports an initialised struct termios
 * - anything else: fails with ENOTTY
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>

#include <sel4test/test.h>
#include "../test.h"

#include "ioctl_table.h"
#include "posix_shim.h"

static int
ioctl_tiocgwinsz(int fd, void *arg)
{
    struct winsize *ws = arg;

    (void)fd;
    if (ws == NULL) {
        return -EINVAL;
    }
    memset(ws, 0, sizeof(*ws));
    ws->ws_row = 25;
    ws->ws_col = 80;
    return 0;
}

static int
ioctl_fionread(int fd, void *arg)
{
    int *pending = arg;

    if (pending == NULL) {
        return -EINVAL;
    }
    /*
     * The pipe is owned by the personality underneath: ask how many bytes
     * are available without consuming them.
     */
    if (px_ioctl(fd, FIONREAD, pending) < 0) {
        return -errno;
    }
    return 0;
}

static int
ioctl_tcgets(int fd, void *arg)
{
    struct termios *t = arg;

    (void)fd;
    if (t == NULL) {
        return -EINVAL;
    }
    memset(t, 0, sizeof(*t));
    t->c_iflag = ICRNL | IXON;
    t->c_oflag = OPOST | ONLCR;
    t->c_cflag = CS8 | CREAD;
    t->c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK;
    t->c_cc[VINTR] = 3;
    t->c_cc[VQUIT] = 28;
    t->c_cc[VERASE] = 127;
    t->c_cc[VKILL] = 21;
    t->c_cc[VEOF] = 4;
    t->c_cc[VTIME] = 0;
    t->c_cc[VMIN] = 1;
    return 0;
}

/* Table of supported requests; the last entry terminates it. */
struct ioctl_entry ioctl_table[IOCTL_TABLE_SIZE + 1] = {
    { TIOCGWINSZ, "TIOCGWINSZ", ioctl_tiocgwinsz },
    { FIONREAD,   "FIONREAD",   ioctl_fionread   },
    { TCGETS,     "TCGETS",     ioctl_tcgets     },
    { 0,          "default",    NULL             },
    { 0,          NULL,         NULL             },
};

int
personality_ioctl(int fd, unsigned long req, void *arg)
{
    switch (req) {
    case TIOCGWINSZ:
        return ioctl_tiocgwinsz(fd, arg);
    case FIONREAD:
        return ioctl_fionread(fd, arg);
    case TCGETS:
        return ioctl_tcgets(fd, arg);
    default:
        return -ENOTTY;
    }
}

static int
test_ioctl_personality(void)
{
    struct winsize ws;
    int fds[2];
    int pending = 0;
    const char msg[] = "hola";
    ssize_t written;
    int ret;

    /* (1) TIOCGWINSZ: the personality reports an 80x25 terminal. */
    memset(&ws, 0, sizeof(ws));
    ret = personality_ioctl(1, TIOCGWINSZ, &ws);
    test_assert(ret == 0 && ws.ws_col == 80 && ws.ws_row == 25);

    /* (2) FIONREAD: pending bytes on a pipe equal the bytes written. */
    if (px_pipe(fds) != 0) {
        test_assert(0);
        return sel4test_get_result();
    }
    written = px_write(fds[1], msg, sizeof(msg) - 1);
    (void)written;
    ret = px_ioctl(fds[0], FIONREAD, &pending);
    test_assert(ret == 0 && pending == (int)(sizeof(msg) - 1));
    px_close(fds[0]);
    px_close(fds[1]);

    /* (3) Unknown request: -ENOTTY. */
    test_eq(personality_ioctl(-1, 0xdeadbeefUL, NULL), -ENOTTY);

    return sel4test_get_result();
}

DEFINE_TEST(ioctl_personality,
            "ioctl: TIOCGWINSZ (80x25), FIONREAD on a pipe, unknown request (ENOTTY)",
            test_ioctl_personality, true)
