/*
 * fs_abi_personality.c - file_operations / VFS personality test.
 *
 * Registers a fake character device whose callbacks return known values
 * and drives it through the mock VFS bridge exactly like a Linux driver:
 * open -> read -> write -> ioctl -> unknown ioctl.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <string.h>

#include <sel4test/test.h>
#include "../test.h"

#include "linux_fs_abi.h"

#define FSABI_DEV_NAME   "fsabi_test"
#define FSABI_DEV_PATH   "/dev/fsabi_test"
#define FSABI_IOCTL_PING 0x5A01U

/*
 * Bytes the fake driver returns from read().  It is writable so
 * private_data can point at it without casting away const.
 */
static char fsabi_payload[] = "fsabi";

static int fsabi_open(struct inode_mock *inode, struct file_mock *filp)
{
    if (inode == NULL || filp == NULL) {
        return -EINVAL;
    }
    filp->private_data = fsabi_payload;
    return 0;
}

static int fsabi_release(struct inode_mock *inode, struct file_mock *filp)
{
    (void)inode;

    if (filp == NULL) {
        return -EINVAL;
    }
    filp->private_data = NULL;
    return 0;
}

static ssize_t fsabi_read(struct file_mock *filp, char *buf, size_t count,
                          loff_t *pos)
{
    size_t len = sizeof(fsabi_payload) - 1;
    size_t n;

    if (filp == NULL || buf == NULL || pos == NULL) {
        return -EINVAL;
    }
    if (*pos < 0 || (unsigned long long)*pos >= (unsigned long long)len) {
        return 0;
    }

    n = len - (size_t)*pos;
    if (n > count) {
        n = count;
    }
    memcpy(buf, fsabi_payload + (size_t)*pos, n);
    *pos += (loff_t)n;
    return (ssize_t)n;
}

static ssize_t fsabi_write(struct file_mock *filp, const char *buf,
                           size_t count, loff_t *pos)
{
    if (filp == NULL || buf == NULL || pos == NULL) {
        return -EINVAL;
    }
    /* The mock driver acknowledges the bytes without storing them. */
    *pos += (loff_t)count;
    return (ssize_t)count;
}

static long fsabi_unlocked_ioctl(struct file_mock *filp, unsigned int cmd,
                                 unsigned long arg)
{
    (void)arg;

    if (filp == NULL) {
        return -EINVAL;
    }
    if (cmd == FSABI_IOCTL_PING) {
        return 0x5A;
    }
    return -ENOTTY;
}

static int fsabi_mmap(struct file_mock *filp, void *vma)
{
    (void)filp;
    (void)vma;
    return -ENODEV; /* this mock device has no MMIO region */
}

static const struct file_operations fsabi_fops = {
    .open = fsabi_open,
    .release = fsabi_release,
    .read = fsabi_read,
    .write = fsabi_write,
    .unlocked_ioctl = fsabi_unlocked_ioctl,
    .mmap = fsabi_mmap,
};

static int test_fs_abi_personality(void)
{
    struct file_mock file;
    char buf[16];
    loff_t pos = 0;
    ssize_t n;
    ssize_t written;
    long ioctl_ret;

    memset(&file, 0, sizeof(file));

    /* (1) Registro del char device y apertura por path: OK. */
    test_assert(register_chrdev_mock(0, FSABI_DEV_NAME, &fsabi_fops) == 0 &&
                vfs_open_mock(FSABI_DEV_PATH, &file) == 0);

    /*
     * The driver returns its known bytes; write and the known ioctl are
     * exercised through the same bridge.
     */
    n = vfs_read_mock(&file, buf, sizeof(buf), &pos);
    written = vfs_write_mock(&file, buf, n > 0 ? (size_t)n : 0, &pos);
    ioctl_ret = vfs_ioctl_mock(&file, FSABI_IOCTL_PING, 0);

    /* (2) read devuelve los bytes del driver (y write/ioctl coherentes). */
    test_assert(n == (ssize_t)(sizeof(fsabi_payload) - 1) &&
                memcmp(buf, fsabi_payload, sizeof(fsabi_payload) - 1) == 0 &&
                written == n && ioctl_ret == 0x5A);

    /* (3) ioctl desconocido: -ENOTTY, como en Linux. */
    test_eq(vfs_ioctl_mock(&file, 0xDEADBEEFU, 0), -ENOTTY);

    (void)vfs_release_mock(&file);

    return sel4test_get_result();
}

DEFINE_TEST(fs_abi_personality,
            "file_operations/VFS ABI: open, read de bytes conocidos, ioctl desconocido (ENOTTY)",
            test_fs_abi_personality, true)
