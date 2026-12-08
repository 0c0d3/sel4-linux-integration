/*
 * Personality test del driver core de Linux emulado en userspace.
 *
 * Ejercita el camino completo de un driver:
 *   driver_register_mock() -> device_register_mock() (match + probe)
 *   -> device_unregister_mock() (remove).
 *
 * El device se embebe en una estructura mayor para verificar container_of(),
 * igual que hacen los drivers reales con drvdata.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <string.h>

#include <sel4test/test.h>
#include "../test.h"

#include "linux_device_abi.h"

/* Device con estado propio: el struct device_mock no es el objeto completo. */
struct fake_chip {
    struct device_mock dev; /* container_of(dev, struct fake_chip, dev) */
    int irq;
    int probe_calls;
    int remove_calls;
};

static int chip_probe(struct device_mock *dev)
{
    struct fake_chip *chip;

    if (dev == NULL) {
        return DEV_ABI_EINVAL;
    }

    chip = container_of(dev, struct fake_chip, dev);
    chip->probe_calls++;
    dev->drvdata = chip;
    dev_info(dev, "probe: irq=%d\n", chip->irq);

    return DEV_ABI_OK;
}

static void chip_remove(struct device_mock *dev)
{
    struct fake_chip *chip;

    if (dev == NULL) {
        return;
    }

    chip = container_of(dev, struct fake_chip, dev);
    chip->remove_calls++;
    dev->drvdata = NULL; /* libera lo que dejó probe */
    dev_info(dev, "remove: drvdata liberado\n");
}

/* Estático para que un re-registro sea idempotente entre corridas. */
static struct driver_mock chip_driver = {
    .name = "mock-chip",
    .probe = chip_probe,
    .remove = chip_remove,
};

static int test_device_abi_personality(env_t env)
{
    struct fake_chip chip;
    int rc;

    (void)env;

    memset(&chip, 0, sizeof(chip));
    chip.dev.name = "mock-chip";
    chip.dev.id = 1;
    chip.irq = 42;

    rc = driver_register_mock(&chip_driver);
    if (rc != DEV_ABI_OK) {
        return rc;
    }

    rc = device_register_mock(&chip.dev);
    if (rc != DEV_ABI_OK) {
        return rc;
    }

    /* (1) el matching por nombre llegó a llamar probe. */
    test_eq(chip.probe_calls, 1);

    /* (2) probe dejó drvdata apuntando al chip (vía container_of). */
    test_assert(chip.dev.drvdata == &chip);

    device_unregister_mock(&chip.dev);

    /* (3) remove se ejecutó y liberó el drvdata. */
    test_assert(chip.remove_calls == 1 && chip.dev.drvdata == NULL);

    return sel4test_get_result();
}

DEFINE_TEST(device_abi_personality,
            "device ABI: match driver/device, probe setea drvdata, remove lo libera",
            test_device_abi_personality, true)
