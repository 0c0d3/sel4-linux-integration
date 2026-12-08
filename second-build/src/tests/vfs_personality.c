/*
 * Minimal userspace VFS: a static file-descriptor table with two backends.
 *
 *  - pipe: ring buffer living in shared memory (a mapped frame) plus two
 *          seL4 notification objects used as data-ready / space-ready events.
 *  - file: an in-memory file backed by a mapped frame.
 *
 * The module is deliberately kernel-free: everything is built on the
 * primitives a userspace server already has (vka, vspace, notifications).
 * Multi-threaded / cross-process use only needs the shared frame mapped in
 * the peer VSpace and the notification caps copied into its CSpace; see
 * NOTES.md for the details and the current limitations.
 *
 * Drop-in location: sel4test-tests/src/tests/vfs_test.c
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <autoconf.h>
#include <sel4/sel4.h>
#include <vka/object.h>
#include <vka/capops.h>
#include <vspace/vspace.h>
#include <string.h>

#include "../helpers.h"

/* ------------------------------------------------------------------ */
/* Error codes: negative, errno-like.  The VFS never asserts/aborts.   */
/* ------------------------------------------------------------------ */
#define VFS_EBADF   (-9)    /* invalid or closed descriptor               */
#define VFS_EAGAIN  (-11)   /* pipe empty, writer still open (non-block)  */
#define VFS_ENOMEM  (-12)   /* kernel object allocation failed           */
#define VFS_EFAULT  (-14)   /* NULL buffer with count > 0                */
#define VFS_EBUSY   (-16)   /* vfs_init on a table with open descriptors */
#define VFS_EINVAL  (-22)   /* bad argument                              */
#define VFS_EMFILE  (-24)   /* no free descriptor / backend slot         */
#define VFS_ENOSPC  (-28)   /* pipe or file buffer full                  */
#define VFS_ESPIPE  (-29)   /* seek on a non-seekable object              */
#define VFS_EPIPE   (-32)   /* write with no reader left                 */

/* ------------------------------------------------------------------ */
/* Static configuration and tables                                    */
/* ------------------------------------------------------------------ */
#define VFS_MAX_FDS        8
#define VFS_MAX_PIPES      2
#define VFS_MAX_FILES      2

/* Ring buffer capacity; deliberately smaller than a page so the whole
 * shared structure fits comfortably in one 4K frame. */
#define VFS_PIPE_CAPACITY  128

/* One page; a file can use at most this much of it. */
#define VFS_MEMFILE_SIZE  4096

/* Badges delivered by the pipe notifications.  A writer/reader thread can
 * wait on the unbadged notification cap and tell the events apart. */
#define VFS_BADGE_DATA     1
#define VFS_BADGE_SPACE    2

/* Seek origins, kept local so the module does not depend on stdio. */
#define VFS_SEEK_SET 0
#define VFS_SEEK_CUR 1
#define VFS_SEEK_END 2

typedef enum {
    VFS_FD_FREE = 0,
    VFS_FD_PIPE_READ,
    VFS_FD_PIPE_WRITE,
    VFS_FD_MEMFILE
} vfs_fd_type_t;

/* One slot of the descriptor table: state, backend type and offset. */
typedef struct {
    int open;                /* state: 1 while the descriptor is valid  */
    vfs_fd_type_t type;      /* backend kind                            */
    int backend;             /* index into pipe_table[]/file_table[]     */
    size_t offset;           /* bytes read/written through this fd      */
} vfs_fd_t;

/* The part of a pipe that lives in the shared frame.  A peer process maps
 * the same frame and sees exactly these fields. */
typedef struct {
    volatile uint32_t head;  /* index of the next byte to read          */
    volatile uint32_t tail;  /* index of the next byte to write         */
    volatile uint32_t used;  /* bytes currently stored                 */
    uint8_t buf[VFS_PIPE_CAPACITY];
} vfs_pipe_shm_t;

/* Local (per-CSpace) bookkeeping for a pipe.  The notification caps are
 * *not* in shared memory: capabilities are CSpace-local. */
typedef struct {
    int in_use;
    int readers;
    int writers;
    vfs_pipe_shm_t *shm;      /* mapped shared frame                    */
    vka_object_t data_ready;  /* wait side (unbadged)                   */
    vka_object_t space_ready;
    cspacepath_t data_signal; /* badged copies used to signal           */
    cspacepath_t space_signal;
} vfs_pipe_t;

typedef struct {
    int in_use;
    uint8_t *base;            /* mapped frame                            */
    size_t size;              /* usable bytes                            */
} vfs_memfile_t;

static vfs_fd_t fd_table[VFS_MAX_FDS];
static vfs_pipe_t pipe_table[VFS_MAX_PIPES];
static vfs_memfile_t file_table[VFS_MAX_FILES];

static vka_t *vfs_vka;
static vspace_t *vfs_vspace;
static int vfs_initialised;

/* ------------------------------------------------------------------ */
/* Internal helpers                                                   */
/* ------------------------------------------------------------------ */
static int fd_alloc(vfs_fd_type_t type, int backend)
{
    for (int i = 0; i < VFS_MAX_FDS; i++) {
        if (!fd_table[i].open) {
            fd_table[i].open = 1;
            fd_table[i].type = type;
            fd_table[i].backend = backend;
            fd_table[i].offset = 0;
            return i;
        }
    }
    return VFS_EMFILE;
}

static void fd_release(int fd)
{
    memset(&fd_table[fd], 0, sizeof(fd_table[fd]));
}

/* Returns 0 for a valid in-use descriptor, VFS_EBADF otherwise. */
static int fd_valid(int fd)
{
    if (fd < 0 || fd >= VFS_MAX_FDS) {
        return VFS_EBADF;
    }
    if (!fd_table[fd].open) {
        return VFS_EBADF;
    }
    return 0;
}

static void pipe_destroy(vfs_pipe_t *pipe)
{
    if (!pipe->in_use) {
        return;
    }
    vspace_unmap_pages(vfs_vspace, pipe->shm, 1, seL4_PageBits, vfs_vka);
    vka_cnode_delete(&pipe->data_signal);
    vka_cspace_free_path(vfs_vka, pipe->data_signal);
    vka_cnode_delete(&pipe->space_signal);
    vka_cspace_free_path(vfs_vka, pipe->space_signal);
    vka_free_object(vfs_vka, &pipe->data_ready);
    vka_free_object(vfs_vka, &pipe->space_ready);
    memset(pipe, 0, sizeof(*pipe));
}

/* Mint a badged copy of an unbadged notification cap so that seL4_Signal
 * delivers a distinguishable badge to whoever waits on the original. */
static int mint_badged(cspacepath_t *dest, seL4_CPtr src_cap, seL4_Word badge)
{
    cspacepath_t src;
    vka_cspace_make_path(vfs_vka, src_cap, &src);
    if (vka_cspace_alloc_path(vfs_vka, dest) != 0) {
        return VFS_ENOMEM;
    }
    if (vka_cnode_mint(dest, &src, seL4_AllRights, badge) != 0) {
        vka_cspace_free_path(vfs_vka, *dest);
        return VFS_ENOMEM;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

/* Initialise the module.  Call once, with the env vka/vspace. */
int vfs_init(vka_t *vka, vspace_t *vspace)
{
    if (vka == NULL || vspace == NULL) {
        return VFS_EINVAL;
    }
    for (int i = 0; i < VFS_MAX_FDS; i++) {
        if (fd_table[i].open) {
            return VFS_EBUSY;
        }
    }
    memset(fd_table, 0, sizeof(fd_table));
    memset(pipe_table, 0, sizeof(pipe_table));
    memset(file_table, 0, sizeof(file_table));
    vfs_vka = vka;
    vfs_vspace = vspace;
    vfs_initialised = 1;
    return 0;
}

/* Create a pipe.  On success fds[0] is the read end, fds[1] the write end. */
int vfs_open_pipe(int fds[2])
{
    if (!vfs_initialised) {
        return VFS_EINVAL;
    }
    if (fds == NULL) {
        return VFS_EFAULT;
    }

    int pi;
    for (pi = 0; pi < VFS_MAX_PIPES; pi++) {
        if (!pipe_table[pi].in_use) {
            break;
        }
    }
    if (pi == VFS_MAX_PIPES) {
        return VFS_EMFILE;
    }

    vfs_pipe_t *pipe = &pipe_table[pi];
    memset(pipe, 0, sizeof(*pipe));

    pipe->shm = vspace_new_pages(vfs_vspace, seL4_AllRights, 1, seL4_PageBits);
    if (pipe->shm == NULL) {
        return VFS_ENOMEM;
    }
    pipe->shm->head = 0;
    pipe->shm->tail = 0;
    pipe->shm->used = 0;

    if (vka_alloc_notification(vfs_vka, &pipe->data_ready) != 0) {
        vspace_unmap_pages(vfs_vspace, pipe->shm, 1, seL4_PageBits, vfs_vka);
        return VFS_ENOMEM;
    }
    if (vka_alloc_notification(vfs_vka, &pipe->space_ready) != 0) {
        vka_free_object(vfs_vka, &pipe->data_ready);
        vspace_unmap_pages(vfs_vspace, pipe->shm, 1, seL4_PageBits, vfs_vka);
        return VFS_ENOMEM;
    }

    int err = mint_badged(&pipe->data_signal, pipe->data_ready.cptr, VFS_BADGE_DATA);
    if (err != 0) {
        vka_free_object(vfs_vka, &pipe->space_ready);
        vka_free_object(vfs_vka, &pipe->data_ready);
        vspace_unmap_pages(vfs_vspace, pipe->shm, 1, seL4_PageBits, vfs_vka);
        return err;
    }
    err = mint_badged(&pipe->space_signal, pipe->space_ready.cptr, VFS_BADGE_SPACE);
    if (err != 0) {
        vka_cnode_delete(&pipe->data_signal);
        vka_cspace_free_path(vfs_vka, pipe->data_signal);
        vka_free_object(vfs_vka, &pipe->space_ready);
        vka_free_object(vfs_vka, &pipe->data_ready);
        vspace_unmap_pages(vfs_vspace, pipe->shm, 1, seL4_PageBits, vfs_vka);
        return err;
    }

    pipe->in_use = 1;
    pipe->readers = 1;
    pipe->writers = 1;

    int rfd = fd_alloc(VFS_FD_PIPE_READ, pi);
    if (rfd < 0) {
        pipe_destroy(pipe);
        return rfd;
    }
    int wfd = fd_alloc(VFS_FD_PIPE_WRITE, pi);
    if (wfd < 0) {
        fd_release(rfd);
        pipe_destroy(pipe);
        return wfd;
    }

    fds[0] = rfd;
    fds[1] = wfd;
    return 0;
}

/* Create an in-memory file of `size` bytes.  Returns a descriptor or a
 * negative error code. */
int vfs_open_memfile(size_t size)
{
    if (!vfs_initialised) {
        return VFS_EINVAL;
    }
    if (size == 0 || size > VFS_MEMFILE_SIZE) {
        return VFS_EINVAL;
    }

    int fi;
    for (fi = 0; fi < VFS_MAX_FILES; fi++) {
        if (!file_table[fi].in_use) {
            break;
        }
    }
    if (fi == VFS_MAX_FILES) {
        return VFS_EMFILE;
    }

    vfs_memfile_t *file = &file_table[fi];
    memset(file, 0, sizeof(*file));
    file->base = vspace_new_pages(vfs_vspace, seL4_AllRights, 1, seL4_PageBits);
    if (file->base == NULL) {
        return VFS_ENOMEM;
    }
    file->size = size;
    file->in_use = 1;

    int fd = fd_alloc(VFS_FD_MEMFILE, fi);
    if (fd < 0) {
        vspace_unmap_pages(vfs_vspace, file->base, 1, seL4_PageBits, vfs_vka);
        memset(file, 0, sizeof(*file));
        return fd;
    }
    return fd;
}

/* Read up to count bytes.  Returns bytes read (0 at EOF), or an error. */
int vfs_read(int fd, void *buf, size_t count)
{
    int err = fd_valid(fd);
    if (err != 0) {
        return err;
    }
    if (count > 0 && buf == NULL) {
        return VFS_EFAULT;
    }
    if (count == 0) {
        return 0;
    }

    vfs_fd_t *entry = &fd_table[fd];

    if (entry->type == VFS_FD_PIPE_READ) {
        vfs_pipe_t *pipe = &pipe_table[entry->backend];
        if (!pipe->in_use) {
            return VFS_EBADF;
        }
        if (pipe->shm->used == 0) {
            /* EOF once the last writer is gone, otherwise non-blocking. */
            return pipe->writers == 0 ? 0 : VFS_EAGAIN;
        }
        size_t n = count < pipe->shm->used ? count : pipe->shm->used;
        uint8_t *dst = buf;
        for (size_t i = 0; i < n; i++) {
            dst[i] = pipe->shm->buf[pipe->shm->head];
            pipe->shm->head = (pipe->shm->head + 1) % VFS_PIPE_CAPACITY;
        }
        pipe->shm->used -= (uint32_t)n;
        entry->offset += n;
        seL4_Signal(pipe->space_signal.capPtr);
        return (int)n;
    }

    if (entry->type == VFS_FD_MEMFILE) {
        vfs_memfile_t *file = &file_table[entry->backend];
        if (!file->in_use) {
            return VFS_EBADF;
        }
        if (entry->offset >= file->size) {
            return 0;
        }
        size_t n = file->size - entry->offset;
        if (n > count) {
            n = count;
        }
        memcpy(buf, file->base + entry->offset, n);
        entry->offset += n;
        return (int)n;
    }

    /* write-only descriptor */
    return VFS_EBADF;
}

/* Write up to count bytes.  Returns bytes written, or an error. */
int vfs_write(int fd, const void *buf, size_t count)
{
    int err = fd_valid(fd);
    if (err != 0) {
        return err;
    }
    if (count > 0 && buf == NULL) {
        return VFS_EFAULT;
    }
    if (count == 0) {
        return 0;
    }

    vfs_fd_t *entry = &fd_table[fd];

    if (entry->type == VFS_FD_PIPE_WRITE) {
        vfs_pipe_t *pipe = &pipe_table[entry->backend];
        if (!pipe->in_use) {
            return VFS_EBADF;
        }
        if (pipe->readers == 0) {
            return VFS_EPIPE;
        }
        size_t space = VFS_PIPE_CAPACITY - pipe->shm->used;
        if (space == 0) {
            return VFS_ENOSPC;
        }
        size_t n = count < space ? count : space;
        const uint8_t *src = buf;
        for (size_t i = 0; i < n; i++) {
            pipe->shm->buf[pipe->shm->tail] = src[i];
            pipe->shm->tail = (pipe->shm->tail + 1) % VFS_PIPE_CAPACITY;
        }
        pipe->shm->used += (uint32_t)n;
        entry->offset += n;
        seL4_Signal(pipe->data_signal.capPtr);
        return (int)n;
    }

    if (entry->type == VFS_FD_MEMFILE) {
        vfs_memfile_t *file = &file_table[entry->backend];
        if (!file->in_use) {
            return VFS_EBADF;
        }
        if (entry->offset >= file->size) {
            return VFS_ENOSPC;
        }
        size_t n = file->size - entry->offset;
        if (n > count) {
            n = count;
        }
        memcpy(file->base + entry->offset, buf, n);
        entry->offset += n;
        return (int)n;
    }

    /* read-only descriptor */
    return VFS_EBADF;
}

/* Close a descriptor.  Returns 0 or VFS_EBADF. */
int vfs_close(int fd)
{
    int err = fd_valid(fd);
    if (err != 0) {
        return err;
    }

    vfs_fd_t *entry = &fd_table[fd];

    if (entry->type == VFS_FD_PIPE_READ || entry->type == VFS_FD_PIPE_WRITE) {
        vfs_pipe_t *pipe = &pipe_table[entry->backend];
        if (entry->type == VFS_FD_PIPE_READ) {
            pipe->readers--;
        } else {
            pipe->writers--;
        }
        if (pipe->readers == 0 && pipe->writers == 0) {
            pipe_destroy(pipe);
        }
    } else if (entry->type == VFS_FD_MEMFILE) {
        vfs_memfile_t *file = &file_table[entry->backend];
        if (file->in_use) {
            vspace_unmap_pages(vfs_vspace, file->base, 1, seL4_PageBits, vfs_vka);
            memset(file, 0, sizeof(*file));
        }
    }

    fd_release(fd);
    return 0;
}

/* Current offset of a descriptor, or VFS_EBADF. */
int vfs_tell(int fd)
{
    int err = fd_valid(fd);
    if (err != 0) {
        return err;
    }
    return (int)fd_table[fd].offset;
}

/* Seek within a memory file.  Pipes are not seekable (VFS_ESPIPE). */
int vfs_lseek(int fd, int offset, int whence)
{
    int err = fd_valid(fd);
    if (err != 0) {
        return err;
    }

    vfs_fd_t *entry = &fd_table[fd];
    if (entry->type != VFS_FD_MEMFILE) {
        return VFS_ESPIPE;
    }
    vfs_memfile_t *file = &file_table[entry->backend];
    if (!file->in_use) {
        return VFS_EBADF;
    }

    long base;
    switch (whence) {
    case VFS_SEEK_SET:
        base = 0;
        break;
    case VFS_SEEK_CUR:
        base = (long)entry->offset;
        break;
    case VFS_SEEK_END:
        base = (long)file->size;
        break;
    default:
        return VFS_EINVAL;
    }

    long new_offset = base + offset;
    if (new_offset < 0 || (size_t)new_offset > file->size) {
        return VFS_EINVAL;
    }
    entry->offset = (size_t)new_offset;
    return (int)new_offset;
}

/* Hand out the notification caps of a pipe so a waiter can block on them.
 * The badge (VFS_BADGE_DATA / VFS_BADGE_SPACE) identifies the event. */
int vfs_pipe_wait_caps(int fd, seL4_CPtr *data_ready, seL4_CPtr *space_ready)
{
    if (data_ready == NULL || space_ready == NULL) {
        return VFS_EFAULT;
    }
    int err = fd_valid(fd);
    if (err != 0) {
        return err;
    }
    vfs_fd_t *entry = &fd_table[fd];
    if (entry->type != VFS_FD_PIPE_READ && entry->type != VFS_FD_PIPE_WRITE) {
        return VFS_EBADF;
    }
    vfs_pipe_t *pipe = &pipe_table[entry->backend];
    if (!pipe->in_use) {
        return VFS_EBADF;
    }
    *data_ready = pipe->data_ready.cptr;
    *space_ready = pipe->space_ready.cptr;
    return 0;
}

/* ------------------------------------------------------------------ */
/* sel4test case                                                      */
/* ------------------------------------------------------------------ */
static int test_vfs_minimal(env_t env)
{
    char buf[64];
    char fill[64];
    int fds[2] = { -1, -1 };
    int n;

    test_eq(vfs_init(&env->vka, &env->vspace), 0);

    /* Invalid descriptors are rejected before anything is open. */
    test_eq(vfs_read(-1, buf, 1), VFS_EBADF);
    test_eq(vfs_write(VFS_MAX_FDS, buf, 1), VFS_EBADF);
    test_eq(vfs_close(0), VFS_EBADF);
    test_eq(vfs_tell(0), VFS_EBADF);
    test_eq(vfs_open_pipe(NULL), VFS_EFAULT);

    /* ---------------- pipe backend ---------------- */
    int pipe_err = vfs_open_pipe(fds);
    test_eq(pipe_err, 0);
    if (pipe_err == 0) {
        int rfd = fds[0];
        int wfd = fds[1];
        seL4_CPtr data_ready = 0;
        seL4_CPtr space_ready = 0;
        seL4_Word badge = 0;
        seL4_MessageInfo_t info;

        test_check(rfd >= 0 && wfd >= 0 && rfd != wfd);

        /* NULL buffer on a valid fd is an error, not a crash. */
        test_eq(vfs_read(rfd, NULL, 1), VFS_EFAULT);
        test_eq(vfs_write(wfd, NULL, 1), VFS_EFAULT);

        /* Direction is enforced: read end is not writable, and vice versa. */
        test_eq(vfs_read(wfd, buf, 1), VFS_EBADF);
        test_eq(vfs_write(rfd, "x", 1), VFS_EBADF);

        /* Write through the pipe and check the offset bookkeeping. */
        n = vfs_write(wfd, "hola seL4", 9);
        test_eq(n, 9);
        test_eq(vfs_tell(wfd), 9);

        /* The write signalled the data-ready notification (badge 1). */
        test_eq(vfs_pipe_wait_caps(rfd, &data_ready, &space_ready), 0);
        if (data_ready != 0) {
            info = seL4_Poll(data_ready, &badge);
            (void)info;
            test_eq(badge, (seL4_Word)VFS_BADGE_DATA);
        }

        /* Read in two chunks; offsets advance by the bytes consumed. */
        n = vfs_read(rfd, buf, 4);
        test_eq(n, 4);
        test_eq(memcmp(buf, "hola", 4), 0);
        test_eq(vfs_tell(rfd), 4);

        /* The read signalled the space-ready notification (badge 2). */
        badge = 0;
        if (space_ready != 0) {
            info = seL4_Poll(space_ready, &badge);
            (void)info;
            test_eq(badge, (seL4_Word)VFS_BADGE_SPACE);
        }

        n = vfs_read(rfd, buf, sizeof(buf));
        test_eq(n, 5);
        test_eq(memcmp(buf, " seL4", 5), 0);
        test_eq(vfs_tell(rfd), 9);

        /* Empty pipe with the writer still open: non-blocking EAGAIN. */
        test_eq(vfs_read(rfd, buf, 1), VFS_EAGAIN);

        /* Fill the ring buffer: partial writes succeed, then ENOSPC. */
        memset(fill, 'A', sizeof(fill));
        int total = 0;
        while ((n = vfs_write(wfd, fill, sizeof(fill))) > 0) {
            total += n;
        }
        test_eq(n, VFS_ENOSPC);
        test_eq(total, VFS_PIPE_CAPACITY);

        /* Making room lets a new write through. */
        n = vfs_read(rfd, buf, 16);
        test_eq(n, 16);
        n = vfs_write(wfd, "0123456789", 10);
        test_eq(n, 10);

        /* Closing the write end invalidates the descriptor. */
        test_eq(vfs_close(wfd), 0);
        test_eq(vfs_write(wfd, "x", 1), VFS_EBADF);
        test_eq(vfs_close(wfd), VFS_EBADF);

        /* Drain; with no writer left an empty pipe reports EOF (0). */
        int drained = 0;
        while ((n = vfs_read(rfd, buf, sizeof(buf))) > 0) {
            drained += n;
        }
        test_eq(n, 0);
        test_eq(drained, VFS_PIPE_CAPACITY - 16 + 10);

        test_eq(vfs_close(rfd), 0);
        test_eq(vfs_read(rfd, buf, 1), VFS_EBADF);
        test_eq(vfs_lseek(rfd, 0, VFS_SEEK_SET), VFS_EBADF);
    }

    /* A write with no reader left is EPIPE, not a crash. */
    int fds2[2] = { -1, -1 };
    if (vfs_open_pipe(fds2) == 0) {
        test_eq(vfs_close(fds2[0]), 0);
        test_eq(vfs_write(fds2[1], "x", 1), VFS_EPIPE);
        test_eq(vfs_close(fds2[1]), 0);
    }

    /* ---------------- memory-file backend ---------------- */
    int mfd = vfs_open_memfile(64);
    test_check(mfd >= 0);
    if (mfd >= 0) {
        char mbuf[32];

        test_eq(vfs_write(mfd, "hola mundo", 10), 10);
        test_eq(vfs_tell(mfd), 10);

        test_eq(vfs_lseek(mfd, 0, VFS_SEEK_SET), 0);
        n = vfs_read(mfd, mbuf, 5);
        test_eq(n, 5);
        test_eq(memcmp(mbuf, "hola ", 5), 0);
        test_eq(vfs_tell(mfd), 5);

        n = vfs_read(mfd, mbuf, 5);
        test_eq(n, 5);
        test_eq(memcmp(mbuf, "mundo", 5), 0);
        test_eq(vfs_tell(mfd), 10);

        /* EOF is only reported at the end of the file. */
        test_eq(vfs_lseek(mfd, 0, VFS_SEEK_END), 64);
        test_eq(vfs_read(mfd, mbuf, 1), 0);

        /* Fill the file from offset 10: last partial write, then ENOSPC. */
        test_eq(vfs_lseek(mfd, 10, VFS_SEEK_SET), 10);
        memset(fill, 'B', sizeof(fill));
        while ((n = vfs_write(mfd, fill, sizeof(fill))) > 0) {
            /* keep writing */
        }
        test_eq(n, VFS_ENOSPC);
        test_eq(vfs_tell(mfd), 64);

        /* Out-of-range seeks are rejected. */
        test_eq(vfs_lseek(mfd, -1, VFS_SEEK_SET), VFS_EINVAL);
        test_eq(vfs_lseek(mfd, 0, 42), VFS_EINVAL);
        test_eq(vfs_lseek(mfd, 1, VFS_SEEK_END), VFS_EINVAL);

        /* Exhaust the backend table, then recover. */
        int mfd2 = vfs_open_memfile(16);
        test_check(mfd2 >= 0);
        if (mfd2 >= 0) {
            test_eq(vfs_open_memfile(16), VFS_EMFILE);
            test_eq(vfs_close(mfd2), 0);
        }

        test_eq(vfs_close(mfd), 0);
        test_eq(vfs_read(mfd, mbuf, 1), VFS_EBADF);
        test_eq(vfs_write(mfd, "x", 1), VFS_EBADF);
        test_eq(vfs_close(mfd), VFS_EBADF);
    }

    /* Invalid sizes never touch the tables. */
    test_eq(vfs_open_memfile(0), VFS_EINVAL);
    test_eq(vfs_open_memfile(VFS_MEMFILE_SIZE + 1), VFS_EINVAL);

    return sel4test_get_result();
}
DEFINE_TEST(LVFS0001, "VFS mínimo: tabla de fds, pipe (shm+notificación) y archivo en memoria",
            test_vfs_minimal, true)
