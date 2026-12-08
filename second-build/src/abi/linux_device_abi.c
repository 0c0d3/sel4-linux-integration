/*
 * Implementación de la ABI mínima del driver core de Linux en userspace.
 *
 * El bus es una tabla estática de punteros a driver_mock. No se asigna
 * memoria: los drivers y devices los provee quien usa la ABI.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "linux_device_abi.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

char log_buf[DEV_ABI_LOG_SIZE];
int log_len;

static struct driver_mock *driver_table[DEV_ABI_MAX_DRIVERS];
static int driver_count;

/*
 * Agrega una línea de log al buffer global, truncando si no entra.
 * Mantiene log_buf NUL-terminado y log_len siempre dentro del buffer.
 */
static void log_vwrite(const char *level, const struct device_mock *dev,
                       const char *fmt, va_list args)
{
    const char *name = (dev != NULL && dev->name != NULL) ? dev->name
                                                         : "(sin device)";
    int remaining;
    int prefix_len;
    int body_len;

    if (level == NULL) {
        level = "log";
    }
    if (fmt == NULL) {
        fmt = "";
    }

    /* Defensa ante un log_len corrupto por otro usuario del buffer. */
    if (log_len < 0) {
        log_len = 0;
    }
    if (log_len >= DEV_ABI_LOG_SIZE) {
        log_len = DEV_ABI_LOG_SIZE - 1;
    }

    remaining = DEV_ABI_LOG_SIZE - log_len;
    if (remaining <= 1) {
        log_buf[log_len] = '\0';
        return; /* buffer lleno */
    }

    prefix_len = snprintf(log_buf + log_len, (size_t)remaining,
                          "%s: %s: ", level, name);
    if (prefix_len < 0) {
        log_buf[log_len] = '\0';
        return;
    }
    if (prefix_len > remaining - 1) {
        prefix_len = remaining - 1;
    }

    body_len = vsnprintf(log_buf + log_len + prefix_len,
                         (size_t)(remaining - prefix_len), fmt, args);
    if (body_len < 0) {
        body_len = 0;
    }
    if (body_len > remaining - prefix_len - 1) {
        body_len = remaining - prefix_len - 1;
    }

    log_len += prefix_len + body_len;
    log_buf[log_len] = '\0';
}

void dev_err(const struct device_mock *dev, const char *fmt, ...)
{
    va_list args;

    va_start(args, fmt);
    log_vwrite("err", dev, fmt, args);
    va_end(args);
}

void dev_info(const struct device_mock *dev, const char *fmt, ...)
{
    va_list args;

    va_start(args, fmt);
    log_vwrite("info", dev, fmt, args);
    va_end(args);
}

void dev_warn(const struct device_mock *dev, const char *fmt, ...)
{
    va_list args;

    va_start(args, fmt);
    log_vwrite("warn", dev, fmt, args);
    va_end(args);
}

int bus_match_mock(const char *dev_name, const char *drv_name)
{
    if (dev_name == NULL || drv_name == NULL) {
        return 0;
    }

    return strcmp(dev_name, drv_name) == 0;
}

int driver_register_mock(struct driver_mock *drv)
{
    int i;

    if (drv == NULL || drv->name == NULL) {
        return DEV_ABI_EINVAL;
    }

    /* Idempotente: el mismo driver registrado dos veces no ocupa lugar. */
    for (i = 0; i < driver_count; i++) {
        if (driver_table[i] == drv) {
            return DEV_ABI_OK;
        }
    }

    if (driver_count >= DEV_ABI_MAX_DRIVERS) {
        return DEV_ABI_ENOSPC;
    }

    driver_table[driver_count++] = drv;
    return DEV_ABI_OK;
}

int device_register_mock(struct device_mock *dev)
{
    struct driver_mock *drv;
    int i;
    int rc;

    if (dev == NULL || dev->name == NULL) {
        dev_err(dev, "device_register_mock: device inválido\n");
        return DEV_ABI_EINVAL;
    }

    for (i = 0; i < driver_count; i++) {
        drv = driver_table[i];
        if (drv == NULL || drv->name == NULL) {
            continue;
        }
        if (!bus_match_mock(dev->name, drv->name)) {
            continue;
        }

        /*
         * El driver core completa las ops del device desde el driver antes
         * del bind, igual que Linux al asociar driver y device.
         */
        if (dev->probe == NULL) {
            dev->probe = drv->probe;
        }
        if (dev->remove == NULL) {
            dev->remove = drv->remove;
        }

        if (dev->probe == NULL) {
            dev_warn(dev, "el driver %s no tiene probe\n", drv->name);
            return DEV_ABI_EINVAL;
        }

        rc = dev->probe(dev);
        if (rc != DEV_ABI_OK) {
            dev_err(dev, "probe de %s falló: %d\n", drv->name, rc);
            return rc;
        }

        dev_info(dev, "bound a %s\n", drv->name);
        return DEV_ABI_OK;
    }

    dev_warn(dev, "ningún driver registrado hace match\n");
    return DEV_ABI_ENODEV;
}

void device_unregister_mock(struct device_mock *dev)
{
    if (dev == NULL) {
        return;
    }

    if (dev->remove == NULL) {
        dev_warn(dev, "unregister sin callback remove\n");
        return;
    }

    dev_info(dev, "unbind\n");
    dev->remove(dev);
}
