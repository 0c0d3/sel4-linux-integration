/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef LINUX_HW_ABI_H
#define LINUX_HW_ABI_H

void *ioremap_mock(unsigned long phys, unsigned long size);
void iounmap_mock(void *addr);
unsigned int readl_mock(void *addr);
void writel_mock(unsigned int val, void *addr);
void *dma_alloc_coherent_mock(unsigned long size, unsigned long *phys);
void dma_free_coherent_mock(void *addr, unsigned long size);
int request_irq_mock(unsigned int irq, void (*handler)(int));
void free_irq_mock(unsigned int irq);

#endif /* LINUX_HW_ABI_H */
