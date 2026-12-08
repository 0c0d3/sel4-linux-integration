/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Generic userspace implementation of the Linux hardware ABI mocks.
 * No seL4 vka/vspace dependencies: plain libc allocation only.
 */
#include "linux_hw_abi.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define HW_ABI_MAX 8

struct iomap_entry {
    void *addr;
    unsigned long phys;
    int used;
};

struct dma_entry {
    void *addr;
    unsigned long size;
    int used;
};

struct irq_entry {
    unsigned int irq;
    void (*handler)(int);
    int used;
};

static struct iomap_entry iomaps[HW_ABI_MAX];
static struct dma_entry dmas[HW_ABI_MAX];
static struct irq_entry irqs[HW_ABI_MAX];

static struct iomap_entry *find_iomap(void *addr)
{
    int i;

    for (i = 0; i < HW_ABI_MAX; i++) {
        if (iomaps[i].used && iomaps[i].addr == addr)
            return &iomaps[i];
    }
    return NULL;
}

static struct dma_entry *find_dma(void *addr)
{
    int i;

    for (i = 0; i < HW_ABI_MAX; i++) {
        if (dmas[i].used && dmas[i].addr == addr)
            return &dmas[i];
    }
    return NULL;
}

void *ioremap_mock(unsigned long phys, unsigned long size)
{
    void *addr = NULL;
    int i;

    if (size == 0)
        size = 1;

    if (posix_memalign(&addr, 4096, size) != 0)
        return NULL;

    for (i = 0; i < HW_ABI_MAX; i++) {
        if (!iomaps[i].used) {
            iomaps[i].addr = addr;
            iomaps[i].phys = phys;
            iomaps[i].used = 1;
            return addr;
        }
    }

    /* Mapping table full: do not leak the allocation. */
    free(addr);
    return NULL;
}

void iounmap_mock(void *addr)
{
    struct iomap_entry *e;

    if (addr == NULL)
        return;

    e = find_iomap(addr);
    if (e == NULL)
        return;

    free(e->addr);
    e->addr = NULL;
    e->phys = 0;
    e->used = 0;
}

unsigned int readl_mock(void *addr)
{
    uint32_t val = 0;

    if (addr == NULL)
        return 0;

    memcpy(&val, addr, sizeof(val));
    return (unsigned int)val;
}

void writel_mock(unsigned int val, void *addr)
{
    uint32_t v = (uint32_t)val;

    if (addr == NULL)
        return;

    memcpy(addr, &v, sizeof(v));
}

void *dma_alloc_coherent_mock(unsigned long size, unsigned long *phys)
{
    void *addr = NULL;
    int i;

    if (phys == NULL)
        return NULL;

    if (size == 0)
        size = 1;

    if (posix_memalign(&addr, 4096, size) != 0)
        return NULL;

    for (i = 0; i < HW_ABI_MAX; i++) {
        if (!dmas[i].used) {
            dmas[i].addr = addr;
            dmas[i].size = size;
            dmas[i].used = 1;
            /* Fictional deterministic "physical" address, not real DMA. */
            *phys = (unsigned long)addr + 0x10000000UL;
            return addr;
        }
    }

    free(addr);
    return NULL;
}

void dma_free_coherent_mock(void *addr, unsigned long size)
{
    struct dma_entry *e;

    (void)size;

    if (addr == NULL)
        return;

    e = find_dma(addr);
    if (e == NULL)
        return;

    free(e->addr);
    e->addr = NULL;
    e->size = 0;
    e->used = 0;
}

int request_irq_mock(unsigned int irq, void (*handler)(int))
{
    int i;

    if (handler == NULL)
        return -1;

    for (i = 0; i < HW_ABI_MAX; i++) {
        if (irqs[i].used && irqs[i].irq == irq)
            return -1;
    }

    for (i = 0; i < HW_ABI_MAX; i++) {
        if (!irqs[i].used) {
            irqs[i].irq = irq;
            irqs[i].handler = handler;
            irqs[i].used = 1;
            return 0;
        }
    }

    return -1;
}

void free_irq_mock(unsigned int irq)
{
    int i;

    for (i = 0; i < HW_ABI_MAX; i++) {
        if (irqs[i].used && irqs[i].irq == irq) {
            irqs[i].irq = 0;
            irqs[i].handler = NULL;
            irqs[i].used = 0;
            return;
        }
    }
}
