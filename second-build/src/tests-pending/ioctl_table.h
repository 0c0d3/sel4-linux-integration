/*
 * Table of ioctl requests supported by the Linux personality.
 *
 * Each entry maps a request code to its handler.  The table is terminated
 * by an entry whose name and handler are NULL.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef IOCTL_TABLE_H
#define IOCTL_TABLE_H

struct ioctl_entry {
    unsigned long req;
    const char *name;
    int (*handler)(int fd, void *arg);
};

/*
 * Number of useful entries (TIOCGWINSZ, FIONREAD, TCGETS and the default
 * case), not counting the NULL terminator.
 */
#define IOCTL_TABLE_SIZE 4

extern struct ioctl_entry ioctl_table[IOCTL_TABLE_SIZE + 1];

#endif /* IOCTL_TABLE_H */
