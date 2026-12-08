/*
 * Minimal VFS bridge for the procfs personality.
 *
 * Each virtual file is described by its path, a read callback with
 * read()/lseek() semantics (copy at most max bytes starting at offset,
 * return 0 at end of file, -1 on error) and size, the maximum number of
 * bytes the file can produce; the callback returns the actual length.
 *
 * procfs_lookup() is the "open" step: it resolves a path to its entry, or
 * returns NULL when the file does not exist.  The read callbacks live in
 * procfs_personality.c; this file contains helpers only and defines no test.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <string.h>

/* Upper bounds for the generated files; must match procfs_personality.c. */
#define PROCFS_STATUS_MAX  512
#define PROCFS_CPUINFO_MAX 512
#define PROCFS_MEMINFO_MAX 256

struct procfs_file {
    const char *path;
    int (*read)(char *buf, int max, int offset);
    int size;
};

/* Implemented in procfs_personality.c. */
extern int procfs_read_status(char *buf, int max, int offset);
extern int procfs_read_cpuinfo(char *buf, int max, int offset);
extern int procfs_read_meminfo(char *buf, int max, int offset);

static const struct procfs_file procfs_files[] = {
    { "/proc/self/status", procfs_read_status, PROCFS_STATUS_MAX },
    { "/proc/cpuinfo", procfs_read_cpuinfo, PROCFS_CPUINFO_MAX },
    { "/proc/meminfo", procfs_read_meminfo, PROCFS_MEMINFO_MAX },
};

/* Resolve a virtual path to its entry ("open"), NULL if it does not exist. */
const struct procfs_file *procfs_lookup(const char *path);

const struct procfs_file *procfs_lookup(const char *path)
{
    size_t i;

    if (path == NULL) {
        return NULL;
    }
    for (i = 0; i < sizeof(procfs_files) / sizeof(procfs_files[0]); i++) {
        if (strcmp(path, procfs_files[i].path) == 0) {
            return &procfs_files[i];
        }
    }
    return NULL;
}
