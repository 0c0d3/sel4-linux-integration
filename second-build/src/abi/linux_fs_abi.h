/*
 * linux_fs_abi.h - minimal Linux char-device ABI for userspace drivers.
 *
 * A driver compiled against this header sees the pieces of the Linux
 * kernel API it needs for a character device: struct file_operations with
 * simplified callback signatures, the inode/file handles passed to them,
 * device-number helpers and the ERR_PTR() error convention.
 *
 * The bridge behind it (linux_fs_abi.c) keeps a static table of registered
 * devices and dispatches open/read/write/ioctl/release to the driver.  No
 * Linux kernel headers are required.
 *
 * dev_t, ssize_t and loff_t are only defined when the libc has not
 * provided them yet; LINUX_FS_ABI_HAVE_{DEV_T,SSIZE_T,LOFF_T} can be
 * predefined to suppress a typedef explicitly.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef LINUX_FS_ABI_H
#define LINUX_FS_ABI_H

#include <stddef.h>

/* ------------------------------------------------------------------ */
/* Basic kernel types                                                 */
/* ------------------------------------------------------------------ */

#if !defined(LINUX_FS_ABI_HAVE_DEV_T) && \
    !defined(__dev_t_defined) && !defined(__DEFINED_dev_t) && \
    !defined(_DEV_T_DECLARED) && !defined(_DEV_T_DEFINED)
/* Linux encodes a device number in 32 bits: major:minor. */
typedef unsigned int dev_t;
#endif

#if !defined(LINUX_FS_ABI_HAVE_SSIZE_T) && \
    !defined(__ssize_t_defined) && !defined(__DEFINED_ssize_t) && \
    !defined(_SSIZE_T_DEFINED) && !defined(_SSIZE_T_DECLARED)
typedef long ssize_t;
#endif

#if !defined(LINUX_FS_ABI_HAVE_LOFF_T) && \
    !defined(__loff_t_defined) && !defined(__DEFINED_loff_t) && \
    !defined(_LOFF_T_DECLARED) && !defined(_LOFF_T_DEFINED)
typedef long long loff_t;
#endif

/* ------------------------------------------------------------------ */
/* Inode and file handles                                             */
/* ------------------------------------------------------------------ */

/*
 * Kernel objects are mocked with plain structs: a driver only reads the
 * fields below, it never allocates them itself.
 */
struct inode_mock {
    unsigned long i_ino;   /* inode number                             */
    unsigned int i_mode;   /* file type and permissions (S_IFCHR|0600) */
    dev_t i_rdev;          /* device number (MKDEV(major, minor))      */
    void *i_private;       /* driver-private pointer                   */
};

struct file_mock {
    struct inode_mock *f_inode; /* inode this file was opened on       */
    unsigned int f_flags;       /* open(2) flags, preserved by the VFS */
    void *private_data;         /* driver-private pointer             */
};

/* ------------------------------------------------------------------ */
/* struct file_operations                                             */
/* ------------------------------------------------------------------ */

/*
 * Simplified Linux signatures: __user annotations and struct
 * vm_area_struct are replaced by plain pointers.  Any callback may be
 * NULL; the bridge decides what a missing callback means (see
 * linux_fs_abi.c).
 */
struct file_operations {
    int (*open)(struct inode_mock *inode, struct file_mock *filp);
    int (*release)(struct inode_mock *inode, struct file_mock *filp);
    ssize_t (*read)(struct file_mock *filp, char *buf, size_t count,
                    loff_t *f_pos);
    ssize_t (*write)(struct file_mock *filp, const char *buf, size_t count,
                     loff_t *f_pos);
    long (*unlocked_ioctl)(struct file_mock *filp, unsigned int cmd,
                           unsigned long arg);
    int (*mmap)(struct file_mock *filp, void *vma);
};

#ifndef S_IFCHR
#define S_IFCHR 0020000
#endif

/* ------------------------------------------------------------------ */
/* Device numbers (same encoding as Linux)                            */
/* ------------------------------------------------------------------ */

/* 12-bit major, 20-bit minor. */
#ifndef MINORBITS
#define MINORBITS 20
#endif
#ifndef MINORMASK
#define MINORMASK ((1U << MINORBITS) - 1U)
#endif
#ifndef MAJOR
#define MAJOR(dev) ((unsigned int)((dev) >> MINORBITS))
#endif
#ifndef MINOR
#define MINOR(dev) ((unsigned int)((dev) & MINORMASK))
#endif
#ifndef MKDEV
#define MKDEV(ma, mi) \
    ((((unsigned int)(ma)) << MINORBITS) | ((unsigned int)(mi) & MINORMASK))
#endif

/* ------------------------------------------------------------------ */
/* Error pointers (same convention as Linux)                          */
/* ------------------------------------------------------------------ */

#ifndef MAX_ERRNO
#define MAX_ERRNO 4095
#endif
#ifndef IS_ERR_VALUE
#define IS_ERR_VALUE(x) ((unsigned long)(x) >= (unsigned long)-MAX_ERRNO)
#endif

#ifndef IS_ERR
static inline void *ERR_PTR(long error)
{
    return (void *)error;
}

static inline long PTR_ERR(const void *ptr)
{
    return (long)ptr;
}

static inline int IS_ERR(const void *ptr)
{
    return IS_ERR_VALUE((unsigned long)ptr);
}

#define IS_ERR_OR_NULL(ptr) (!(ptr) || IS_ERR(ptr))
#endif

/* ------------------------------------------------------------------ */
/* Small errno subset used by the bridge (Linux values)               */
/* ------------------------------------------------------------------ */

#ifndef ENOMEM
#define ENOMEM 12
#endif
#ifndef EFAULT
#define EFAULT 14
#endif
#ifndef EBUSY
#define EBUSY 16
#endif
#ifndef ENODEV
#define ENODEV 19
#endif
#ifndef EINVAL
#define EINVAL 22
#endif
#ifndef ENOTTY
#define ENOTTY 25
#endif

/* ------------------------------------------------------------------ */
/* Mock VFS bridge (implemented in linux_fs_abi.c)                    */
/* ------------------------------------------------------------------ */

/* Maximum number of character devices the static table can hold. */
#ifndef LINUX_FS_ABI_MAX_CHRDEV
#define LINUX_FS_ABI_MAX_CHRDEV 16
#endif

/*
 * Register a character device.  major == 0 asks for a dynamic major.
 * "name" is the device name; vfs_open_mock() accepts both "name" and
 * "/dev/name".  Returns 0 on success or a negative errno.
 */
int register_chrdev_mock(unsigned int major, const char *name,
                         const struct file_operations *fops);

/* Resolve path, fill *f and call fops->open (if any). 0 or -errno. */
int vfs_open_mock(const char *path, struct file_mock *f);

/* Call fops->release (if any) and clear *f. 0 or -errno. */
int vfs_release_mock(struct file_mock *f);

/* Call fops->read; -ENODEV when the driver has no read callback. */
ssize_t vfs_read_mock(struct file_mock *f, char *buf, size_t count,
                      loff_t *pos);

/* Call fops->write; -ENODEV when the driver has no write callback. */
ssize_t vfs_write_mock(struct file_mock *f, const char *buf, size_t count,
                       loff_t *pos);

/* Call fops->unlocked_ioctl; -ENOTTY when the driver has no ioctl. */
long vfs_ioctl_mock(struct file_mock *f, unsigned int cmd, unsigned long arg);

#endif /* LINUX_FS_ABI_H */
