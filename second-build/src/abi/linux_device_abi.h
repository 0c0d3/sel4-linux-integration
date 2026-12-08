/*
 * Emulación de la ABI del driver core de Linux para drivers en userspace
 * sobre seL4.
 *
 * Un driver Linux típico (platform_driver + device) usa:
 *   - struct device / struct driver,
 *   - registro en el bus (driver_register / device_register),
 *   - matching por nombre (bus_match / of_match),
 *   - probe/remove con drvdata,
 *   - logging (dev_err / dev_info / dev_warn).
 *
 * Este header y linux_device_abi.c proveen esas piezas en C puro, sin
 * depender del kernel Linux ni de seL4, de modo que el mismo driver compila
 * en userspace. No hay hardware real: el "bus" es una tabla estática.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef LINUX_DEVICE_ABI_H
#define LINUX_DEVICE_ABI_H

#include <stddef.h>

/* Tabla estática de drivers registrados. */
#define DEV_ABI_MAX_DRIVERS 8

/* Buffer compartido por dev_err/dev_info/dev_warn. */
#define DEV_ABI_LOG_SIZE 1024

/* Códigos de retorno: 0 éxito, negativo error (estilo driver core). */
#define DEV_ABI_OK      0
#define DEV_ABI_EINVAL (-1) /* argumento inválido */
#define DEV_ABI_ENOSPC (-2) /* tabla de drivers llena */
#define DEV_ABI_ENODEV (-3) /* ningún driver hace match con el device */

struct device_mock {
    const char *name;
    unsigned int id;
    void *drvdata;
    int (*probe)(struct device_mock *);
    void (*remove)(struct device_mock *);
};

struct driver_mock {
    const char *name;
    int (*probe)(struct device_mock *);
    void (*remove)(struct device_mock *);
};

/*
 * container_of compatible con Linux: dado un puntero a un miembro,
 * devuelve el puntero al objeto que lo contiene.
 */
#define container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - offsetof(type, member)))

/*
 * of_match compatible: en este bus mínimo el match es por nombre, así que
 * la macro delega en bus_match_mock(). Devuelve 1 si coinciden, 0 si no.
 */
#define of_match(dev, drv) \
    bus_match_mock(((dev) != NULL) ? (dev)->name : NULL, \
                   ((drv) != NULL) ? (drv)->name : NULL)

/*
 * Log del driver core. log_len es la cantidad de caracteres válidos en
 * log_buf (sin contar el NUL final).
 */
extern char log_buf[DEV_ABI_LOG_SIZE];
extern int log_len;

/*
 * Registra un driver en el bus estático.
 * Devuelve DEV_ABI_OK, DEV_ABI_EINVAL o DEV_ABI_ENOSPC.
 * Registrar dos veces el mismo puntero es idempotente.
 */
int driver_register_mock(struct driver_mock *drv);

/*
 * Registra un device: busca un driver por nombre y, si hay match,
 * completa las ops del device desde el driver y llama probe().
 * Devuelve DEV_ABI_OK, DEV_ABI_EINVAL o DEV_ABI_ENODEV, o el error de probe.
 */
int device_register_mock(struct device_mock *dev);

/* Desregistra un device llamando a su callback remove() (si existe). */
void device_unregister_mock(struct device_mock *dev);

/* Match de bus por nombre. Devuelve 1 si coinciden, 0 si no. */
int bus_match_mock(const char *dev_name, const char *drv_name);

/* Logging con formato, append al buffer global log_buf. */
void dev_err(const struct device_mock *dev, const char *fmt, ...);
void dev_info(const struct device_mock *dev, const char *fmt, ...);
void dev_warn(const struct device_mock *dev, const char *fmt, ...);

#endif /* LINUX_DEVICE_ABI_H */
