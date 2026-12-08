/*
 * linux_fs_abi.c - userspace bridge for the mock Linux char-device ABI.
 *
 * Keeps a static table of at most LINUX_FS_ABI_MAX_CHRDEV character
 * devices and dispatches the VFS entry points (open/read/write/ioctl/
 * release) to the struct file_operations registered by each driver.
 * This is the layer that lets a Linux driver be recompiled in userspace:
 * the driver only sees linux_fs_abi.h, never seL4 or the real kernel.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stddef.h>
#include <string.h>

#include "linux_fs_abi.h"

/* Longest device name kept in the table (including the NUL). */
#define CHRDEV_NAME_MAX 64

/* Range used when register_chrdev_mock() is called with major == 0. */
#define CHRDEV_DYN_MAJOR_FIRST 240U
#define CHRDEV_DYN_MAJOR_LAST  255U

struct chrdev_entry {
    int in_use;
    unsigned int major;
    char name[CHRDEV_NAME_MAX];
    const struct file_operations *fops;
    struct inode_mock inode;
};

/* Static device table: no allocation and no locking in this mock. */
static struct chrdev_entry chrdev_table[LINUX_FS_ABI_MAX_CHRDEV];

/* First free major in the dynamic range, 0 when the range is exhausted. */
static unsigned int alloc_dynamic_major(void)
{
    unsigned int major;
    size_t i;
    int used;

    for (major = CHRDEV_DYN_MAJOR_FIRST;
         major <= CHRDEV_DYN_MAJOR_LAST; major++) {
        used = 0;
        for (i = 0; i < LINUX_FS_ABI_MAX_CHRDEV; i++) {
            if (chrdev_table[i].in_use &&
                chrdev_table[i].major == major) {
                used = 1;
                break;
            }
        }
        if (!used) {
            return major;
        }
    }
    return 0;
}

/* Resolve "name" or "/dev/name" to a registered device. */
static struct chrdev_entry *find_by_path(const char *path)
{
    const char *name;
    size_t i;

    if (path == NULL) {
        return NULL;
    }

    name = path;
    if (strncmp(path, "/dev/", 5) == 0) {
        name = path + 5;
    }

    for (i = 0; i < LINUX_FS_ABI_MAX_CHRDEV; i++) {
        if (chrdev_table[i].in_use &&
            strcmp(chrdev_table[i].name, name) == 0) {
            return &chrdev_table[i];
        }
    }
    return NULL;
}

/* Resolve the static inode handed out by vfs_open_mock() to its device. */
static struct chrdev_entry *find_by_inode(struct inode_mock *inode)
{
    size_t i;

    if (inode == NULL) {
        return NULL;
    }
    for (i = 0; i < LINUX_FS_ABI_MAX_CHRDEV; i++) {
        if (chrdev_table[i].in_use && &chrdev_table[i].inode == inode) {
            return &chrdev_table[i];
        }
    }
    return NULL;
}

int register_chrdev_mock(unsigned int major, const char *name,
                         const struct file_operations *fops)
{
    int slot = -1;
    size_t i;
    size_t len;

    if (name == NULL || fops == NULL) {
        return -EINVAL;
    }
    /* A Linux major is 12 bits wide. */
    if (major >= (1U << 12)) {
        return -EINVAL;
    }

    len = strlen(name);
    if (len == 0 || len >= CHRDEV_NAME_MAX) {
        return -EINVAL;
    }

    for (i = 0; i < LINUX_FS_ABI_MAX_CHRDEV; i++) {
        if (!chrdev_table[i].in_use) {
            if (slot < 0) {
                slot = (int)i;
            }
            continue;
        }
        if (strcmp(chrdev_table[i].name, name) == 0) {
            return -EBUSY;
        }
        if (major != 0 && chrdev_table[i].major == major) {
            return -EBUSY;
        }
    }

    if (slot < 0) {
        return -ENOMEM;
    }

    if (major == 0) {
        major = alloc_dynamic_major();
        if (major == 0) {
            return -EBUSY;
        }
    }

    chrdev_table[slot].in_use = 1;
    chrdev_table[slot].major = major;
    memcpy(chrdev_table[slot].name, name, len + 1);
    chrdev_table[slot].fops = fops;
    chrdev_table[slot].inode.i_ino = (unsigned long)slot + 1UL;
    chrdev_table[slot].inode.i_mode = (unsigned int)S_IFCHR | 0600U;
    chrdev_table[slot].inode.i_rdev = MKDEV(major, 0);
    chrdev_table[slot].inode.i_private = NULL;

    return 0;
}

int vfs_open_mock(const char *path, struct file_mock *f)
{
    struct chrdev_entry *entry;
    int ret;

    if (path == NULL || f == NULL) {
        return -EINVAL;
    }

    entry = find_by_path(path);
    if (entry == NULL || entry->fops == NULL) {
        return -ENODEV;
    }

    f->f_inode = &entry->inode;
    f->private_data = NULL;

    /* open is optional in Linux: a missing callback means success. */
    if (entry->fops->open != NULL) {
        ret = entry->fops->open(f->f_inode, f);
        if (ret != 0) {
            f->f_inode = NULL;
            f->private_data = NULL;
            return ret;
        }
    }
    return 0;
}

int vfs_release_mock(struct file_mock *f)
{
    struct chrdev_entry *entry;
    int ret = 0;

    if (f == NULL || f->f_inode == NULL) {
        return -EINVAL;
    }

    entry = find_by_inode(f->f_inode);
    if (entry == NULL || entry->fops == NULL) {
        return -ENODEV;
    }

    if (entry->fops->release != NULL) {
        ret = entry->fops->release(f->f_inode, f);
    }
    f->f_inode = NULL;
    f->private_data = NULL;
    return ret;
}

ssize_t vfs_read_mock(struct file_mock *f, char *buf, size_t count,
                      loff_t *pos)
{
    struct chrdev_entry *entry;

    if (f == NULL || f->f_inode == NULL || pos == NULL) {
        return -EINVAL;
    }
    if (count > 0 && buf == NULL) {
        return -EFAULT;
    }

    entry = find_by_inode(f->f_inode);
    if (entry == NULL || entry->fops == NULL || entry->fops->read == NULL) {
        return -ENODEV;
    }

    if (count == 0) {
        return 0;
    }
    return entry->fops->read(f, buf, count, pos);
}

ssize_t vfs_write_mock(struct file_mock *f, const char *buf, size_t count,
                       loff_t *pos)
{
    struct chrdev_entry *entry;

    if (f == NULL || f->f_inode == NULL || pos == NULL) {
        return -EINVAL;
    }
    if (count > 0 && buf == NULL) {
        return -EFAULT;
    }

    entry = find_by_inode(f->f_inode);
    if (entry == NULL || entry->fops == NULL || entry->fops->write == NULL) {
        return -ENODEV;
    }

    if (count == 0) {
        return 0;
    }
    return entry->fops->write(f, buf, count, pos);
}

long vfs_ioctl_mock(struct file_mock *f, unsigned int cmd, unsigned long arg)
{
    struct chrdev_entry *entry;

    if (f == NULL || f->f_inode == NULL) {
        return -EINVAL;
    }

    entry = find_by_inode(f->f_inode);
    if (entry == NULL || entry->fops == NULL) {
        return -ENODEV;
    }
    if (entry->fops->unlocked_ioctl == NULL) {
        return -ENOTTY;
    }
    return entry->fops->unlocked_ioctl(f, cmd, arg);
}
