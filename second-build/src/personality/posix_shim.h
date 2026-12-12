/*
 * Minimal POSIX-like shim for sel4test personality M0.
 * In-memory fd table (pipes, memfiles, socketpairs) so pending/unverified
 * personality tests can run without a Linux kernel/POSIX service.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <termios.h>
#include <unistd.h>

#ifndef AT_FDCWD
#define AT_FDCWD -100
#endif

#define PX_MAX_FDS 32
#define PX_MAX_FILES 8
#define PX_BUF_SIZE 4096
#define PX_PATH_MAX 128

typedef enum { PX_FREE=0, PX_PIPE_R, PX_PIPE_W, PX_FILE, PX_SOCK } px_kind_t;
typedef struct {
    px_kind_t kind;
    int used;
    uint8_t buf[PX_BUF_SIZE];
    size_t head, tail, len, size, off;
    int peer;        /* other end for pipe/socket */
    int flags;
    int bound;
    char path[PX_PATH_MAX];
    mode_t mode;
} px_fd;

static px_fd px_fds[PX_MAX_FDS];
static int px_inited;

static inline void px_init(void) {
    if (px_inited) return;
    memset(px_fds, 0, sizeof(px_fds));
    /* precreate a few virtual files */
    for (int i = 0; i < 3; i++) { px_fds[i].kind = PX_FILE; px_fds[i].used = 1; px_fds[i].mode = S_IFCHR | 0600; }
    /* root dir */
    px_fds[16].kind = PX_FILE; px_fds[16].used = 1; px_fds[16].mode = S_IFDIR | 0755; strncpy(px_fds[16].path, "/", PX_PATH_MAX-1);
    /* /tmp/test_sel4.txt */
    px_fds[17].kind = PX_FILE; px_fds[17].used = 1; px_fds[17].mode = S_IFREG | 0644;
    strncpy(px_fds[17].path, "/tmp/test_sel4.txt", PX_PATH_MAX-1);
    const char *msg = "sel4\n";
    memcpy(px_fds[17].buf, msg, strlen(msg)); px_fds[17].size = strlen(msg);
    px_inited = 1;
}

static inline int px_alloc(px_kind_t k) {
    px_init();
    for (int i = 3; i < PX_MAX_FDS; i++) {
        if (!px_fds[i].used) { memset(&px_fds[i], 0, sizeof(px_fds[i])); px_fds[i].kind = k; px_fds[i].used = 1; return i; }
    }
    errno = EMFILE; return -1;
}

static inline px_fd *px_get(int fd) {
    px_init();
    if (fd < 0 || fd >= PX_MAX_FDS || !px_fds[fd].used) { errno = EBADF; return NULL; }
    return &px_fds[fd];
}

static inline int px_pipe(int p[2]) {
    int r = px_alloc(PX_PIPE_R), w = px_alloc(PX_PIPE_W);
    if (r < 0 || w < 0) return -1;
    px_fds[r].peer = w; px_fds[w].peer = r; p[0] = r; p[1] = w; return 0;
}

static inline ssize_t px_write(int fd, const void *buf, size_t count) {
    if (buf == NULL && count > 0) { errno = EFAULT; return -1; }
    px_fd *f = px_get(fd); if (!f) return -1;
    if (f->kind != PX_PIPE_W && f->kind != PX_FILE && f->kind != PX_SOCK) { errno = EBADF; return -1; }
    if (f->kind == PX_PIPE_W) {
        px_fd *r = px_get(f->peer);
        if (!r || !r->used) { errno = EPIPE; return -1; }
        size_t n = 0; const uint8_t *p = (const uint8_t*)buf;
        while (n < count && r->len < PX_BUF_SIZE) { r->buf[r->tail] = p[n++]; r->tail = (r->tail + 1) % PX_BUF_SIZE; r->len++; }
        if (n == 0 && count > 0) { errno = ENOSPC; return -1; }
        return (ssize_t)n;
    }
    if (f->kind == PX_SOCK) {
        px_fd *peer = (f->peer >= 0) ? px_get(f->peer) : NULL;
        px_fd *dst = peer ? peer : f;
        size_t n = 0; const uint8_t *p = (const uint8_t*)buf;
        while (n < count && dst->len < PX_BUF_SIZE) { dst->buf[dst->tail] = p[n++]; dst->tail = (dst->tail + 1) % PX_BUF_SIZE; dst->len++; }
        return (ssize_t)n;
    }
    /* file */
    size_t n = 0; const uint8_t *p = (const uint8_t*)buf;
    while (n < count && f->off < PX_BUF_SIZE) { f->buf[f->off++] = p[n++]; if (f->off > f->size) f->size = f->off; }
    return (ssize_t)n;
}

static inline ssize_t px_read(int fd, void *buf, size_t count) {
    if (buf == NULL && count > 0) { errno = EFAULT; return -1; }
    px_fd *f = px_get(fd); if (!f) return -1;
    if (count == 0) return 0;
    if (f->kind == PX_PIPE_R || f->kind == PX_SOCK) {
        if (f->len == 0) {
            if (f->kind == PX_PIPE_R) { px_fd *w = px_get(f->peer); if (!w || !w->used) return 0; }
            errno = EAGAIN; return -1;
        }
        size_t n = 0; uint8_t *p = (uint8_t*)buf;
        while (n < count && f->len > 0) { p[n++] = f->buf[f->head]; f->head = (f->head + 1) % PX_BUF_SIZE; f->len--; }
        return (ssize_t)n;
    }
    if (f->kind == PX_FILE) {
        size_t avail = (f->off < f->size) ? (f->size - f->off) : 0;
        size_t n = count < avail ? count : avail;
        memcpy(buf, f->buf + f->off, n); f->off += n; return (ssize_t)n;
    }
    errno = EBADF; return -1;
}

static inline int px_close(int fd) {
    px_fd *f = px_get(fd); if (!f) return -1;
    if (f->kind == PX_PIPE_R || f->kind == PX_PIPE_W) {
        int peer = f->peer; if (peer >= 0 && peer < PX_MAX_FDS) px_fds[peer].peer = -1;
    }
    if (f->kind == PX_SOCK) {
        int peer = f->peer; if (peer >= 0 && peer < PX_MAX_FDS) px_fds[peer].peer = -1;
    }
    memset(f, 0, sizeof(*f)); return 0;
}

static inline off_t px_lseek(int fd, off_t offset, int whence) {
    px_fd *f = px_get(fd); if (!f) return -1;
    if (f->kind != PX_FILE) { errno = ESPIPE; return -1; }
    long base = 0;
    if (whence == SEEK_SET) base = 0;
    else if (whence == SEEK_CUR) base = (long)f->off;
    else if (whence == SEEK_END) base = (long)f->size;
    else { errno = EINVAL; return -1; }
    long n = base + (long)offset;
    if (n < 0) { errno = EINVAL; return -1; }
    f->off = (size_t)n; return (off_t)f->off;
}

static inline int px_openat(int dirfd, const char *path, int flags, mode_t mode) {
    (void)flags; (void)mode; px_init();
    if (path == NULL) { errno = EFAULT; return -1; }
    if (dirfd != AT_FDCWD && px_get(dirfd) == NULL) return -1;
    for (int i = 0; i < PX_MAX_FDS; i++) {
        if (px_fds[i].used && px_fds[i].kind == PX_FILE && px_fds[i].path[0] && strcmp(px_fds[i].path, path) == 0) {
            int fd = px_alloc(PX_FILE); if (fd < 0) return -1;
            px_fd *f = &px_fds[fd]; memcpy(f->buf, px_fds[i].buf, PX_BUF_SIZE);
            f->size = px_fds[i].size; f->mode = px_fds[i].mode; strncpy(f->path, path, PX_PATH_MAX-1);
            f->off = 0; return fd;
        }
    }
    /* create if missing for /tmp paths */
    if (strncmp(path, "/tmp/", 5) == 0) {
        int fd = px_alloc(PX_FILE); if (fd < 0) return -1;
        px_fd *f = &px_fds[fd]; f->mode = S_IFREG | 0644; strncpy(f->path, path, PX_PATH_MAX-1); return fd;
    }
    errno = ENOENT; return -1;
}

static inline int px_stat(const char *path, struct stat *st) {
    px_init();
    if (path == NULL || st == NULL) { errno = EFAULT; return -1; }
    memset(st, 0, sizeof(*st));
    if (strcmp(path, "/") == 0) { st->st_mode = S_IFDIR | 0755; return 0; }
    for (int i = 0; i < PX_MAX_FDS; i++) {
        if (px_fds[i].used && px_fds[i].kind == PX_FILE && px_fds[i].path[0] && strcmp(px_fds[i].path, path) == 0) {
            st->st_mode = px_fds[i].mode ? px_fds[i].mode : (S_IFREG | 0644);
            st->st_size = (off_t)px_fds[i].size; return 0;
        }
    }
    errno = ENOENT; return -1;
}

static inline int px_fstat(int fd, struct stat *st) {
    px_fd *f = px_get(fd); if (!f) return -1;
    if (!st) { errno = EFAULT; return -1; }
    memset(st, 0, sizeof(*st));
    st->st_mode = f->mode ? f->mode : (S_IFREG | 0644); st->st_size = (off_t)f->size; return 0;
}

static inline int px_socket(int domain, int type, int protocol) {
    (void)type; (void)protocol;
    if (domain != AF_UNIX) { errno = EAFNOSUPPORT; return -1; }
    int fd = px_alloc(PX_SOCK); if (fd < 0) return -1;
    px_fds[fd].peer = -1; return fd;
}

static inline int px_socketpair(int domain, int type, int protocol, int sv[2]) {
    (void)type; (void)protocol;
    if (domain != AF_UNIX || !sv) { errno = EINVAL; return -1; }
    int a = px_socket(domain, type, protocol); int b = px_socket(domain, type, protocol);
    if (a < 0 || b < 0) return -1;
    px_fds[a].peer = b; px_fds[b].peer = a; sv[0] = a; sv[1] = b; return 0;
}

static inline int px_bind(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
    (void)addrlen;
    px_fd *f = px_get(sockfd); if (!f) return -1;
    if (addr == NULL) { errno = EFAULT; return -1; }
    const struct sockaddr_un *un = (const struct sockaddr_un *)addr;
    if (f->bound) { errno = EINVAL; return -1; }
    /* EADDRINUSE if path already bound */
    for (int i = 0; i < PX_MAX_FDS; i++) {
        if (px_fds[i].used && px_fds[i].bound && strcmp(px_fds[i].path, un->sun_path) == 0) { errno = EADDRINUSE; return -1; }
    }
    strncpy(f->path, un->sun_path, PX_PATH_MAX-1); f->bound = 1; return 0;
}

static inline int px_connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
    (void)addrlen; px_fd *f = px_get(sockfd); if (!f) return -1;
    if (!addr) { errno = EFAULT; return -1; }
    const struct sockaddr_un *un = (const struct sockaddr_un *)addr;
    for (int i = 0; i < PX_MAX_FDS; i++) {
        if (px_fds[i].used && px_fds[i].bound && strcmp(px_fds[i].path, un->sun_path) == 0) {
            f->peer = i; px_fds[i].peer = sockfd; return 0;
        }
    }
    errno = ENOENT; return -1;
}

static inline int px_poll(struct pollfd *fds, nfds_t nfds, int timeout) {
    (void)timeout;
    int ready = 0;
    for (nfds_t i = 0; i < nfds; i++) {
        fds[i].revents = 0;
        px_fd *f = (fds[i].fd >= 0 && fds[i].fd < PX_MAX_FDS && px_fds[fds[i].fd].used) ? &px_fds[fds[i].fd] : NULL;
        if (!f) { fds[i].revents |= POLLNVAL; ready++; continue; }
        if ((fds[i].events & POLLIN) && (f->len > 0 || (f->kind == PX_FILE && f->off < f->size))) { fds[i].revents |= POLLIN; }
        if ((fds[i].events & POLLIN) && f->kind == PX_PIPE_R) {
            px_fd *w = (f->peer >= 0) ? &px_fds[f->peer] : NULL;
            if (f->len == 0 && (!w || !w->used)) { fds[i].revents |= POLLHUP; }
        }
        if ((fds[i].events & POLLOUT) && (f->kind == PX_PIPE_W || f->kind == PX_SOCK || f->kind == PX_FILE)) { fds[i].revents |= POLLOUT; }
        if (fds[i].revents) ready++;
    }
    return ready;
}

static inline int px_ioctl(int fd, unsigned long req, void *arg) {
    px_init();
    if (fd < 0 || fd >= PX_MAX_FDS || !px_fds[fd].used) { errno = EBADF; return -1; }
    switch (req) {
    case TIOCGWINSZ: {
        struct winsize *ws = (struct winsize *)arg;
        if (!ws) { errno = EINVAL; return -1; }
        memset(ws, 0, sizeof(*ws)); ws->ws_row = 25; ws->ws_col = 80; return 0;
    }
    case FIONREAD: {
        int *p = (int *)arg; if (!p) { errno = EINVAL; return -1; }
        *p = (int)px_fds[fd].len; return 0;
    }
    case TCGETS: {
        struct termios *t = (struct termios *)arg; if (!t) { errno = EINVAL; return -1; }
        memset(t, 0, sizeof(*t)); t->c_cflag = CS8 | CREAD; t->c_lflag = ISIG | ICANON | ECHO; return 0;
    }
    default: errno = ENOTTY; return -1;
    }
}

/* Linux-personality convenience names used by pending tests */
static inline ssize_t sys_read(int fd, void *buf, size_t count) { ssize_t r = px_read(fd, buf, count); if (r < 0) return -errno; return r; }
static inline ssize_t sys_write(int fd, const void *buf, size_t count) { ssize_t r = px_write(fd, buf, count); if (r < 0) return -errno; return r; }
static inline int sys_close(int fd) { int r = px_close(fd); if (r < 0) return -errno; return r; }
static inline int sys_openat(int dirfd, const char *path, int flags, int mode) { int r = px_openat(dirfd, path, flags, (mode_t)mode); if (r < 0) return -errno; return r; }
