/*
 * driver_skeleton.c
 * ---------------------------------------------------------------------------
 * Esqueleto DOCUMENTADO de un driver en userspace seL4 (x86_64 / plataforma
 * pc99, la que usa este árbol de seL4test compilado).
 *
 * NO está pensado para compilar dentro de la suite: es documentación de código
 * con las llamadas reales de la API y referencias `archivo:línea` al árbol de
 * seL4test. Todas las rutas son relativas a:
 *
 *     <sel4test-tree>/
 *
 * Ejemplo tomado de virtio-net (anillo + IRQ) y del driver serial/timer de
 * libplatsupport (MMIO + IRQ).
 *
 * Plataforma verificada en este árbol:
 *   - kernel/gen_config/kernel/gen_config.h:9   CONFIG_ARCH_X86_64
 *   - kernel/gen_config/kernel/gen_config.h:39  CONFIG_PLAT_PC99
 *   - kernel/gen_config/kernel/gen_config.h:90  CONFIG_IRQ_IOAPIC
 *   - kernel/gen_config/kernel/gen_config.h:101 CONFIG_IOMMU deshabilitado
 *   - kernel/gen_config/kernel/gen_config.h:99  CONFIG_VTX deshabilitado
 *
 * Idea general:
 *   init :  descubrir dispositivo (PCI) -> mapear MMIO uncached -> obtener
 *           IRQ handler cap -> crear notificación -> bindear -> inicializar
 *           DMA/anillo -> habilitar interrupciones del dispositivo
 *   loop :  seL4_Wait(notificación) -> demux por badge -> leer/limpiar ISR del
 *           dispositivo -> procesar anillos -> seL4_IRQHandler_Ack
 *   fin  :  Clear IRQ -> borrar caps -> unmap MMIO -> liberar DMA
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <sel4/sel4.h>

/* libsel4platsupport: io_ops + IRQ + device helpers */
#include <sel4platsupport/io.h>
#include <sel4platsupport/device.h>
#include <sel4platsupport/irq.h>

/* libplatsupport: interfaces genéricas (ps_io_ops_t, ps_irq_t, pmem, etc.) */
#include <platsupport/io.h>
#include <platsupport/irq.h>
#include <platsupport/pmem.h>

/* libsel4vka / libsel4vspace */
#include <vka/object.h>
#include <vka/capops.h>
#include <vspace/vspace.h>

/* libsel4utils: DMA por páginas */
#include <sel4utils/page_dma.h>

/* libpci: enumeración PCI en pc99 (usa io_port_ops) */
#include <pci/pci.h>

/* libvirtio: layout del anillo dividido (split ring) */
#include <virtio/virtio_ring.h>
#include <virtio/virtio_pci.h>

/* IDs de virtio-net; en el árbol están en
 * projects/sel4_projects_libs/libsel4vmmplatsupport/include/sel4vmmplatsupport/drivers/virtio.h:14-24
 * (se copian aquí para no depender de un header del VMM). */
#define VIRTIO_PCI_VENDOR_ID     0x1af4
#define VIRTIO_NET_PCI_DEVICE_ID 0x1000

#define RX_QUEUE 0
#define TX_QUEUE 1
#define QUEUE_SIZE 128 /* potencia de 2, requerido por vring_init */

/* ------------------------------------------------------------------------- */
/* 0. Contexto                                                                 */
/* ------------------------------------------------------------------------- */
/*
 * En un root task seL4 ya hay cuatro interfaces bootstrapeadas:
 *
 *   vka_t    vka       -> asignador de objetos/seL4 caps
 *   vspace_t vspace    -> gestor del espacio virtual del proceso
 *   simple_t simple    -> acceso a caps iniciales (IRQControl, IOPortControl..)
 *   ps_io_ops_t io_ops -> MMIO, IRQ, malloc, FDT y DMA para drivers
 *
 * El bootstrap canónico está en
 *   projects/sel4test/apps/sel4test-driver/src/main.c:80-118
 *     - simple_default_init_bootinfo          main.c:611
 *     - bootstrap_use_current_simple         main.c:87
 *     - allocman_make_vka                    main.c:93
 *     - sel4utils_bootstrap_vspace...         main.c:98-100
 *     - sel4platsupport_new_io_ops           main.c:116
 *
 * Ojo con dos piezas que sel4platsupport_new_io_ops NO inicializa:
 *   - io_port_ops:  se inicializa con
 *       sel4platsupport_new_arch_ops(&io_ops, &simple, &vka);
 *     (projects/seL4_libs/libsel4platsupport/src/arch/x86/io_port_ops.c:127-134)
 *   - dma_manager: se inicializa aparte, p.ej.
 *       sel4utils_new_page_dma_alloc(&vka, &vspace, &io_ops.dma_manager);
 *     (projects/seL4_libs/libsel4utils/include/sel4utils/page_dma.h:27)
 *
 * sel4platsupport_new_io_ops: memset a cero + io_mapper + irq_ops + fdt
 *   projects/seL4_libs/libsel4platsupport/src/io.c:324-362
 * La estructura ps_io_ops_t está en
 *   projects/util_libs/libplatsupport/include/platsupport/io.h:490-502
 */

typedef struct {
    /* interfaces seL4 (prestadas por el root task) */
    vka_t       vka;
    vspace_t    vspace;
    simple_t    simple;
    ps_io_ops_t io_ops;

    /* dispositivo PCI */
    libpci_device_t *pci;
    int bar_index;
    uintptr_t bar_paddr;
    size_t bar_size;
    volatile uint8_t *regs;      /* BAR MMIO mapeado UNCACHED */
    size_t regs_size;

    /* IRQ */
    ps_irq_t     irq;
    cspacepath_t irq_handler;   /* cap seL4_IRQHandler                 */
    vka_object_t ntfn;          /* notificación raíz                    */
    cspacepath_t badged_ntfn;   /* copia mintada con badge              */
    seL4_Word    irq_badge;      /* bit que identifica esta IRQ          */

    /* anillo virtio */
    struct vring rx;
    struct vring tx;
    uint16_t     rx_last_used;
    uint16_t     tx_last_used;
    void        *rx_ring_mem;
    void        *tx_ring_mem;
    uintptr_t    rx_ring_phys;
    uintptr_t    tx_ring_phys;
    size_t       rx_ring_bytes;
    size_t       tx_ring_bytes;
} net_driver_t;

/* ------------------------------------------------------------------------- */
/* 1. Acceso MMIO                                                              */
/* ------------------------------------------------------------------------- */
/*
 * `regs` es MMIO mapeado UNCACHED. El compilador no debe reordenar ni cachear
 * los accesos: usar volatile (y barreras cuando se publica un anillo).
 * Ejemplo: projects/util_libs/libplatsupport/src/plat/fvp/serial.c:23
 *   #define REG_PTR(base, off) ((volatile uint32_t *)((base) + (off)))
 */
static inline uint8_t mmio_read8(net_driver_t *d, size_t off)
{
    return *(volatile uint8_t *)(d->regs + off);
}

static inline void mmio_write8(net_driver_t *d, size_t off, uint8_t v)
{
    *(volatile uint8_t *)(d->regs + off) = v;
}

static inline uint16_t mmio_read16(net_driver_t *d, size_t off)
{
    return *(volatile uint16_t *)(d->regs + off);
}

static inline void mmio_write16(net_driver_t *d, size_t off, uint16_t v)
{
    *(volatile uint16_t *)(d->regs + off) = v;
}

static inline uint32_t mmio_read32(net_driver_t *d, size_t off)
{
    return *(volatile uint32_t *)(d->regs + off);
}

static inline void mmio_write32(net_driver_t *d, size_t off, uint32_t v)
{
    *(volatile uint32_t *)(d->regs + off) = v;
}

/* ------------------------------------------------------------------------- */
/* 2. Descubrimiento PCI                                                       */
/* ------------------------------------------------------------------------- */
/*
 * libpci sólo enumera y lee config space; NO asigna recursos ni parsea ACPI
 * _PRT. Ver projects/util_libs/libpci/include/pci/pci.h:20-62.
 *
 * Requiere ps_io_port_ops_t (acceso a 0xCF8/0xCFC):
 *   projects/util_libs/libpci/include/pci/pci.h:14-15 (puertos)
 *   projects/util_libs/libpci/src/pci.c:157-168 (libpci_scan)
 *   projects/util_libs/libpci/src/pci.c:106-109 (interrupt_line/pin y BARs)
 *
 * En x86 cada in/out pide un cap IOPort al kernel y lo borra después:
 *   projects/seL4_libs/libsel4platsupport/src/arch/x86/io_port_ops.c:33,81
 * (caro; libpci hace muchas lecturas de config space).
 */
static int driver_discover_pci(net_driver_t *d)
{
    libpci_scan(d->io_ops.io_port_ops);

    d->pci = libpci_find_device(VIRTIO_PCI_VENDOR_ID, VIRTIO_NET_PCI_DEVICE_ID);
    if (!d->pci) {
        return -1;
    }

    /* Elegir un BAR de memoria. cfg.base_addr_space[] es
     * PCI_BASE_ADDRESS_SPACE_IO o PCI_BASE_ADDRESS_SPACE_MEMORY
     * (projects/util_libs/libpci/include/pci/pci_config.h:18-38,
     *  projects/util_libs/libpci/include/pci/helper.h:78-79).
     * libpci_device_iocfg_get_baseaddr() resuelve BARs de 64 bits:
     *  projects/util_libs/libpci/include/pci/pci_config.h:82-91.
     */
    for (int i = 0; i < 6; i++) {
        if (d->pci->cfg.base_addr[i] != 0 &&
            d->pci->cfg.base_addr_space[i] == PCI_BASE_ADDRESS_SPACE_MEMORY &&
            !d->pci->cfg.base_addr_64H[i]) {
            d->bar_index = i;
            d->bar_paddr = (uintptr_t) libpci_device_iocfg_get_baseaddr(&d->pci->cfg, i);
            d->bar_size  = d->pci->cfg.base_addr_size[i];
            break;
        }
    }

    /* Habilitar MEMORY + bus master en config space (helper.h:18-21). El
     * helper no expone un wrapper de escritura de config space: usar
     * libpci_iowrite(PCI_CONF_PORT_ADDR/DATA,...) o implementarlo. */
    return 0;
}

/* ------------------------------------------------------------------------- */
/* 3. Mapeo de MMIO                                                            */
/* ------------------------------------------------------------------------- */
/*
 * Capas, de abajo hacia arriba:
 *
 * [kernel ABI]
 *   seL4_X86_Page_Map(frame, vspace, vaddr, rights, attr)
 *     build/libsel4/include/interfaces/sel4_client.h:850
 *   seL4_X86_VMAttributes:
 *     kernel/libsel4/arch_include/x86/sel4/arch/types.h:30-38
 *       Default=0 (WriteBack), CacheDisabled=2, Uncacheable=3, WriteCombining=4
 *
 * [vka + vspace]
 *   vka_alloc_frame_at(vka, size_bits, paddr, &frame)
 *     projects/seL4_libs/libsel4vka/include/vka/object.h:212-217
 *     -> vka_utspace_alloc_at (projects/seL4_libs/libsel4vka/include/vka/vka.h:253)
 *   vspace_map_pages(vspace, caps, cookies, rights, num, size_bits, cacheable)
 *     projects/seL4_libs/libsel4vspace/include/vspace/vspace.h:571-594
 *   La selección de atributos por `cacheable`:
 *     projects/seL4_libs/libsel4utils/src/mapping.c:31-32
 *     (cacheable ? Default : Uncached)
 *   En x86: Uncached == seL4_X86_CacheDisabled
 *     projects/seL4_libs/libsel4vspace/arch_include/x86/vspace/arch/page.h:34-37
 *   Camino de la llamada:
 *     projects/seL4_libs/libsel4utils/src/vspace/vspace.c:142-162
 *     -> projects/seL4_libs/libsel4utils/src/mapping.c:86-91
 *     -> mapping.c:18-84 (map_page; attr en 31-32, seL4_X86_Page_Map en 48)
 *
 * [sel4platsupport]
 *   sel4platsupport_alloc_frame_at / sel4platsupport_map_frame_at
 *     projects/seL4_libs/libsel4platsupport/src/device.c:41-65
 *     (vka_alloc_frame_at en 44; vspace_map_pages(..., cacheable=0) en 59)
 *
 * [platsupport]
 *   ps_io_map(&io_ops.io_mapper, paddr, size, cached, flags)
 *     projects/util_libs/libplatsupport/include/platsupport/io.h:72-82
 *   Implementación en este árbol:
 *     projects/seL4_libs/libsel4platsupport/src/io.c:130-224
 *       - frame de dispositivo en el paddr: vka_utspace_alloc_at  io.c:168
 *       - mapeo uncached:                  vspace_map_pages      io.c:181-183
 *     sel4platsupport_new_io_mapper:                              io.c:252-267
 *   El driver serial MMIO lo usa con cached=0:
 *     projects/util_libs/libplatsupport/src/chardev.h:22-32
 */
static int driver_map_mmio(net_driver_t *d, uintptr_t bar_paddr, size_t bar_size)
{
    /* 3.1 Mapeo uncached: cached=0 para registros de dispositivo.
     *     PS_MEM_NORMAL no aporta nada en x86: la implementación de este
     *     árbol ignora `flags` (io.c:195-196 pasa UNUSED ps_mem_flags_t). */
    d->regs = ps_io_map(&d->io_ops.io_mapper, bar_paddr, bar_size,
                       0 /* uncached */, PS_MEM_NORMAL);
    if (!d->regs) {
        return -1;
    }
    d->regs_size = bar_size;

    /* 3.2 Equivalente de bajo nivel, si no se quiere pasar por platsupport:
     *
     *     vka_object_t frame;
     *     sel4platsupport_alloc_frame_at(&d->vka, bar_paddr, seL4_PageBits, &frame);
     *     void *v = vspace_map_pages(&d->vspace, &frame.cptr, &frame.ut,
     *                                seL4_AllRights, 1, seL4_PageBits, 0);
     *     // device.c:41-50 y device.c:59; vspace.h:571-594
     */
    return 0;
}

/* ------------------------------------------------------------------------- */
/* 4. IRQ: obtener handler cap, notificación, badging y binding                 */
/* ------------------------------------------------------------------------- */
/*
 * [kernel ABI]
 *   seL4_IRQControl_Get(irqControl, irq, root, index, depth)
 *     build/libsel4/include/interfaces/sel4_client.h:4754
 *   En x86 con IOAPIC hay que usar además:
 *   seL4_IRQControl_GetIOAPIC(irqControl, root, index, depth,
 *                            ioapic, pin, level, polarity, vector)
 *     build/libsel4/include/interfaces/sel4_client.h:1693
 *   seL4_IRQControl_GetMSI(irqControl, root, index, depth,
 *                         pci_bus, pci_dev, pci_func, handle, vector)
 *     build/libsel4/include/interfaces/sel4_client.h:1765
 *   seL4_IRQHandler_SetNotification(handler, ntfn)
 *     build/libsel4/include/interfaces/sel4_client.h:4862
 *   seL4_IRQHandler_Ack(handler)
 *     build/libsel4/include/interfaces/sel4_client.h:4808
 *   seL4_IRQHandler_Clear(handler)
 *     build/libsel4/include/interfaces/sel4_client.h:4916
 *
 *   El cap IRQControl está en el slot 4 del CNode raíz:
 *     kernel/libsel4/include/sel4/bootinfo_types.h:19
 *   y simple lo expone con simple_get_irq_ctrl():
 *     projects/seL4_libs/libsel4simple/include/simple/simple.h:418-421
 *
 * [simple / libsel4simple-default]
 *   simple_get_IRQ_handler(simple, irq, path)
 *     projects/seL4_libs/libsel4simple/include/simple/simple.h:299-309
 *   x86:
 *     projects/seL4_libs/libsel4simple-default/src/arch/x86/default.c
 *       get_ioapic:  19-26  -> seL4_IRQControl_GetIOAPIC (24)
 *       get_irq:     28-58  -> heurística ISA/PCI (31-54), o
 *                            seL4_IRQControl_Get si no hay IOAPIC (56)
 *       get_msi:     60-67  -> seL4_IRQControl_GetMSI (65)
 *
 * [sel4platsupport / platsupport]
 *   sel4platsupport_copy_irq_cap(vka, simple, &ps_irq, &path)
 *     projects/seL4_libs/libsel4platsupport/src/device.c:15-39
 *   ps_irq_t (PS_NONE/PS_MSI/PS_IOAPIC/PS_INTERRUPT/...):
 *     projects/util_libs/libplatsupport/include/platsupport/irq.h:21-67
 *   En pc99 sólo PS_MSI y PS_IOAPIC llegan al arch_simple:
 *     projects/seL4_libs/libsel4platsupport/src/plat/pc99/device.c:13-26
 *   Interfaz completa (registrar/pair/wait/handle):
 *     projects/seL4_libs/libsel4platsupport/src/irq.c:547-943
 *     - mint con badge + SetNotification + Ack: 209-282 (240, 247, 257)
 *     - seL4_Wait sobre la notificación:        884-913 (907)
 *
 * Semántica del kernel:
 *   - Al llegar una IRQ, el kernel la enmascara y señala la notificación con
 *     el badge del cap de notificación bindeado:
 *       kernel/src/object/interrupt.c:200-280 (signal 224-225, mask 231-235)
 *   - seL4_IRQHandler_Ack desenmascara:
 *       kernel/src/object/interrupt.c:134-165 (maskInterrupt(false) en 162)
 *   - En x86 el número de IRQ que pasa el usuario se desplaza por
 *     irq_user_min (0x20 + 16) y el vector se calcula como irq+0x20:
 *       kernel/src/arch/x86/object/interrupt.c:102-118
 *       kernel/include/plat/pc99/plat/machine.h:20,30-34,53-56
 *     => el parámetro llamado `vector` en la API es un identificador de IRQ,
 *        no el vector de CPU. Debe ser único.
 *   - Sólo puede existir un handler por IRQ; si ya está activo:
 *     seL4_RevokeFirst (kernel/src/arch/x86/object/interrupt.c:112-116).
 *     No hay IRQ sharing.
 */
static int driver_request_irq(net_driver_t *d, int gsi)
{
    int error;

    /* 4.1 Describir la IRQ. En x86 con IOAPIC:
     *     ioapic = 0 (CONFIG_MAX_NUM_IOAPIC=1)
     *     pin    = GSI del dispositivo
     *     level/polarity: heurística de simple-default.c:31-54
     *       (<16: ISA, edge, polaridad alta; >=16: PCI, level, polaridad baja)
     *     vector = identificador de IRQ del kernel (¡único!)
     *     En x86 el rango válido que ve el usuario es 0..107; el kernel suma
     *     irq_user_min=48 (machine.h:33-34,55-56).
     * El driver real debería sacar el GSI de ACPI _PRT, no de interrupt_line.
     */
    d->irq = (ps_irq_t) {
        .type = PS_IOAPIC,
        .ioapic = {
            .ioapic   = 0,
            .pin      = gsi,
            .level    = (gsi >= 16) ? 1 : 0,
            .polarity = (gsi >= 16) ? 1 : 0,
            .vector   = gsi,
        },
    };

    /* 4.2 Slot destino del cap IRQHandler */
    error = vka_cspace_alloc_path(&d->vka, &d->irq_handler);
    if (error) {
        return error;
    }

    /* 4.3 Crear el cap: simple_get_IRQ_handler -> IRQControl_GetIOAPIC
     *     (device.c:15-39; simple.h:299-309; x86/default.c:19-26). */
    error = sel4platsupport_copy_irq_cap(&d->vka, &d->simple, &d->irq, &d->irq_handler);
    if (error) {
        goto fail_irq_slot;
    }

    /* 4.4 Notificación raíz (objeto de 1 slot) */
    error = vka_alloc_notification(&d->vka, &d->ntfn);
    if (error) {
        goto fail_irq_cap;
    }

    /* 4.5 Mintar la notificación con badge. Cada bit del badge identifica una
     *     IRQ (máximo seL4_BadgeBits IRQs por notificación:
     *     projects/seL4_libs/libsel4platsupport/include/sel4platsupport/irq.h:32-36).
     *     Patrón idéntico a projects/seL4_libs/libsel4platsupport/src/timer.c:64-82
     *     y projects/sel4test/apps/sel4test-driver/src/main.c:566-573. */
    cspacepath_t root_ntfn;
    vka_cspace_make_path(&d->vka, d->ntfn.cptr, &root_ntfn);
    error = vka_cspace_alloc_path(&d->vka, &d->badged_ntfn);
    if (error) {
        goto fail_ntfn_object;
    }
    d->irq_badge = BIT(0);
    error = vka_cnode_mint(&d->badged_ntfn, &root_ntfn, seL4_AllRights, d->irq_badge);
    if (error) {
        goto fail_ntfn_slot;
    }

    /* 4.6 Bindear y ACK. El orden importa: SetNotification ANTES de Ack evita
     *     perder una IRQ pendiente (comentario en timer.c:74-75). */
    error = seL4_IRQHandler_SetNotification(d->irq_handler.capPtr, d->badged_ntfn.capPtr);
    if (error) {
        goto fail_minted;
    }
    error = seL4_IRQHandler_Ack(d->irq_handler.capPtr);
    if (error) {
        goto fail_bound;
    }

    return 0;

fail_bound:
    (void) seL4_IRQHandler_Clear(d->irq_handler.capPtr);
fail_minted:
    (void) vka_cnode_delete(&d->badged_ntfn);
fail_ntfn_slot:
    (void) vka_cspace_free_path(&d->vka, d->badged_ntfn);
fail_ntfn_object:
    vka_free_object(&d->vka, &d->ntfn);
fail_irq_cap:
    (void) vka_cnode_delete(&d->irq_handler);
fail_irq_slot:
    (void) vka_cspace_free_path(&d->vka, d->irq_handler);
    return error;
}

/* ------------------------------------------------------------------------- */
/* 5. DMA y anillo                                                             */
/* ------------------------------------------------------------------------- */
/*
 * El anillo compartido con el dispositivo DEBE ser memoria física contigua y
 * accesible por DMA. En los descriptores se publica la dirección FÍSICA
 * ("guest-physical"): projects/util_libs/libvirtio/include/virtio/virtio_ring.h:63-72.
 *
 * DMA con libsel4utils (páginas de 4K, redondeo a potencia de 2):
 *   projects/seL4_libs/libsel4utils/src/page_dma.c:60-154
 *     - untyped normal (no device)                    60-93
 *     - paddr del untyped: vka_utspace_paddr             89
 *     - retype frames seL4_Untyped_Retype                105-106
 *     - mapeo en el vspace                              126-127
 *   projects/seL4_libs/libsel4utils/src/page_dma.c:186-201 (init del manager)
 *   ps_dma_man_t: projects/util_libs/libplatsupport/include/platsupport/io.h:238-245
 *   ps_dma_alloc / ps_dma_pin: io.h:247-... y 204-207
 *
 * En x86 las operaciones de caché para DMA son no-ops (coherencia de hardware):
 *   projects/seL4_libs/libsel4utils/arch_include/x86/sel4utils/arch/cache.h:10-23
 *
 * Estructura del anillo (split virtqueue):
 *   struct vring_desc/avail/used/vring   virtio_ring.h:63-102
 *   vring_init                          virtio_ring.h:133-141
 *   vring_size                          virtio_ring.h:143-148
 *   flags y event idx                   virtio_ring.h:44-60
 */
static int driver_setup_ring(net_driver_t *d)
{
    int error;

    /* 5.1 DMA manager: sel4platsupport_new_io_ops NO lo inicializa
     *     (io.c:326 deja io_ops a cero). */
    error = sel4utils_new_page_dma_alloc(&d->vka, &d->vspace, &d->io_ops.dma_manager);
    if (error) {
        return error;
    }

    /* 5.2 Ring RX */
    d->rx_ring_bytes = vring_size(QUEUE_SIZE, VIRTIO_PCI_VRING_ALIGN);
    d->rx_ring_mem = ps_dma_alloc(&d->io_ops.dma_manager, d->rx_ring_bytes,
                                 VIRTIO_PCI_VRING_ALIGN, 1 /* cached */, PS_MEM_NORMAL);
    if (!d->rx_ring_mem) {
        return -1;
    }
    d->rx_ring_phys = ps_dma_pin(&d->io_ops.dma_manager, d->rx_ring_mem, d->rx_ring_bytes);
    if (!d->rx_ring_phys) {
        return -1;
    }
    vring_init(&d->rx, QUEUE_SIZE, d->rx_ring_mem, VIRTIO_PCI_VRING_ALIGN);

    /* 5.3 Ring TX (análogo) */
    d->tx_ring_bytes = vring_size(QUEUE_SIZE, VIRTIO_PCI_VRING_ALIGN);
    d->tx_ring_mem = ps_dma_alloc(&d->io_ops.dma_manager, d->tx_ring_bytes,
                                 VIRTIO_PCI_VRING_ALIGN, 1, PS_MEM_NORMAL);
    if (!d->tx_ring_mem) {
        return -1;
    }
    d->tx_ring_phys = ps_dma_pin(&d->io_ops.dma_manager, d->tx_ring_mem, d->tx_ring_bytes);
    if (!d->tx_ring_phys) {
        return -1;
    }
    vring_init(&d->tx, QUEUE_SIZE, d->tx_ring_mem, VIRTIO_PCI_VRING_ALIGN);

    /* 5.4 Programar las colas en el dispositivo.
     *     Ejemplo legacy (I/O ports, pero mismo protocolo):
     *       projects/util_libs/libethdrivers/src/virtio_pci.c:184-219
     *       (selección de cola y PFN en 201-215)
     *     OJO: ese driver es virtio-pci LEGACY y usa el BAR de I/O ports
     *     (read_reg8/write_reg8: virtio_pci.c:58-92); guarda mmio_base en 389
     *     pero no lo usa. Un dispositivo "modern" expone common/notify/device
     *     cfg en MMIO y otro layout.
     *     VIRTIO_PCI_QUEUE_PFN espera paddr >> 12:
     *       projects/util_libs/libvirtio/include/virtio/virtio_pci.h:43-66,86-92
     *
     *   mmio_write16(d, VIRTIO_PCI_QUEUE_SEL, RX_QUEUE);
     *   mmio_write32(d, VIRTIO_PCI_QUEUE_PFN, d->rx_ring_phys >> VIRTIO_PCI_QUEUE_ADDR_SHIFT);
     *   mmio_write16(d, VIRTIO_PCI_QUEUE_SEL, TX_QUEUE);
     *   mmio_write32(d, VIRTIO_PCI_QUEUE_PFN, d->tx_ring_phys >> VIRTIO_PCI_QUEUE_ADDR_SHIFT);
     *
     * 5.5 Estado del dispositivo: reset, ACKNOWLEDGE, DRIVER, features, OK.
     *     projects/util_libs/libethdrivers/src/virtio_pci.c:184-219
     */
    return 0;
}

/* ------------------------------------------------------------------------- */
/* 6. Procesamiento del anillo                                                 */
/* ------------------------------------------------------------------------- */
/*
 * El dispositivo escribe en `used` y nosotros leemos `used->idx`. Nosotros
 * escribimos en `avail` y avisamos con el registro QUEUE_NOTIFY.
 * Barreras: virtio_pci.c:286-288 y 348-353.
 */
static void vq_fill_rx(net_driver_t *d)
{
    /* Publicar buffers libres en avail->ring[] y subir avail->idx, igual que
     * projects/util_libs/libethdrivers/src/virtio_pci.c:259-293. */
    (void) d;
}

static void vq_complete_rx(net_driver_t *d)
{
    while (d->rx_last_used != d->rx.used->idx) {
        uint16_t slot = d->rx_last_used % d->rx.num;
        struct vring_used_elem *e = &d->rx.used->ring[slot];
        /* e->id = cabeza de la cadena de descriptores
         * e->len = bytes escritos por el dispositivo */
        (void) e;
        /* driver_net_deliver(d, e->id, e->len); */
        d->rx_last_used++;
    }
    /* projects/util_libs/libethdrivers/src/virtio_pci.c:295-313 */
}

static void vq_complete_tx(net_driver_t *d)
{
    while (d->tx_last_used != d->tx.used->idx) {
        d->tx_last_used++;
        /* devolver el buffer de TX al stack de red */
    }
    /* projects/util_libs/libethdrivers/src/virtio_pci.c:240-257 */
}

static void driver_service_device(net_driver_t *d)
{
    /* 6.1 Leer el ISR: en virtio legacy la lectura limpia/ackea el estado del
     *     dispositivo (projects/util_libs/libvirtio/include/virtio/virtio_pci.h:63-69;
     *     projects/util_libs/libethdrivers/src/virtio_pci.c:365-371).
     *     Para otros dispositivos: leer y escribir el registro de status
     *     (p.ej. GPT: projects/util_libs/libplatsupport/src/mach/imx/gpt.c:198-216,
     *      escribe GPT_SR en 210). */
    uint8_t isr = mmio_read8(d, VIRTIO_PCI_ISR);

    if (isr & 0x1) {             /* cola completada */
        vq_complete_rx(d);
        vq_complete_tx(d);
        vq_fill_rx(d);
        mmio_write16(d, VIRTIO_PCI_QUEUE_NOTIFY, RX_QUEUE);
    }
    if (isr & VIRTIO_PCI_ISR_CONFIG) {
        /* releer configuración (MAC, link, etc.) */
    }
}

/* ------------------------------------------------------------------------- */
/* 7. Bucle principal                                                         */
/* ------------------------------------------------------------------------- */
/*
 * seL4_Wait(src, &badge) recibe en la notificación y devuelve el badge.
 *   kernel/libsel4/include/sel4/syscalls_master.h:180-200
 *   projects/sel4test/apps/sel4test-driver/src/timer.c:65-76 (seL4_Wait en 69)
 *
 * El kernel enmascara la IRQ hasta el Ack (interrupt.c:134-165, 231-235): si el
 * dispositivo sigue señalando nivel alto porque no limpiamos su ISR antes del
 * Ack, se produce un interrupt storm.
 */
static void driver_irq_loop(net_driver_t *d)
{
    for (;;) {
        seL4_Word badge = 0;
        seL4_Wait(d->ntfn.cptr, &badge);

        if (badge & d->irq_badge) {
            driver_service_device(d);
            /* 7.1 Recién ahora desenmascarar la IRQ en el kernel */
            seL4_IRQHandler_Ack(d->irq_handler.capPtr);
        }
        /* Otras fuentes de la misma notificación se demuxan por badge. */
    }
}

/* ------------------------------------------------------------------------- */
/* 8. Init / teardown                                                         */
/* ------------------------------------------------------------------------- */
static int driver_init(net_driver_t *d, uint32_t gsi)
{
    /* d->vka/vspace/simple/io_ops ya están inicializados por el root task.
     * driver_discover_pci() deja bar_paddr/bar_size en `d`. */
    if (driver_map_mmio(d, d->bar_paddr, d->bar_size)) {
        return -1;
    }
    if (driver_request_irq(d, gsi)) {
        goto fail_mmio;
    }
    if (driver_setup_ring(d)) {
        goto fail_irq;
    }

    /* habilitar interrupciones del dispositivo (registro propio del HW) */
    return 0;

fail_irq:
    (void) seL4_IRQHandler_Clear(d->irq_handler.capPtr);
    (void) vka_cnode_delete(&d->badged_ntfn);
    (void) vka_cspace_free_path(&d->vka, d->badged_ntfn);
    vka_free_object(&d->vka, &d->ntfn);
    (void) vka_cnode_delete(&d->irq_handler);
    (void) vka_cspace_free_path(&d->vka, d->irq_handler);
fail_mmio:
    ps_io_unmap(&d->io_ops.io_mapper, (void *) d->regs, d->regs_size);
    return -1;
}

static void driver_destroy(net_driver_t *d)
{
    /* 8.1 Desbindear la IRQ */
    (void) seL4_IRQHandler_Clear(d->irq_handler.capPtr);

    /* 8.2 Borrar la notificación mintada y la raíz */
    (void) vka_cnode_delete(&d->badged_ntfn);
    (void) vka_cspace_free_path(&d->vka, d->badged_ntfn);
    vka_free_object(&d->vka, &d->ntfn);

    /* 8.3 Borrar el cap IRQHandler. Al borrar el último cap el kernel marca
     *     la IRQ inactiva y la enmascara
     *     (kernel/src/object/interrupt.c:186-198, 287-297). */
    (void) vka_cnode_delete(&d->irq_handler);
    (void) vka_cspace_free_path(&d->vka, d->irq_handler);

    /* 8.4 MMIO y DMA */
    ps_io_unmap(&d->io_ops.io_mapper, (void *) d->regs, d->regs_size);
    /* ps_dma_unpin + ps_dma_free de los anillos (io.h:218-221, 187-190) */
}

/* ------------------------------------------------------------------------- */
/* 9. Variante de alto nivel con la interfaz IRQ de libplatsupport             */
/* ------------------------------------------------------------------------- */
#if 0
/*
 * ps_irq_ops_t esconden los caps detrás de IDs:
 *   projects/util_libs/libplatsupport/include/platsupport/irq.h:95-142
 *
 * PERO ps_irq_register() SÓLO crea el cap IRQHandler: NO bindea ninguna
 * notificación (projects/seL4_libs/libsel4platsupport/src/irq.c:284-326).
 * El binding se hace aparte:
 *   - sel4platsupport_irq_provide_ntfn()  irq.c:605-630
 *   - sel4platsupport_irq_set_ntfn()      irq.c:716-740
 *   - o manualmente (mint + SetNotification + Ack) como en timer.c:64-82
 *
 * Y alguien debe esperar en la notificación y despachar:
 *   sel4platsupport_irq_wait(&irq_ops, ntfn_id, wait_mask, &leftover)
 *     projects/seL4_libs/libsel4platsupport/src/irq.c:884-913 (seL4_Wait 907)
 *   El callback corre desde serve_irq (irq.c:848-882) y DEBE llamar a
 *   acknowledge_fn(ack_data) cuando terminó de atender el dispositivo.
 */
static void my_irq_cb(void *data, ps_irq_acknowledge_fn_t ack, void *ack_data)
{
    net_driver_t *d = data;
    driver_service_device(d);   /* leer ISR + procesar anillo */
    ack(ack_data);              /* -> seL4_IRQHandler_Ack: irq.c:534 */
}

static void app_irq_loop(net_driver_t *d)
{
    irq_id_t irq_id = ps_irq_register(&d->io_ops.irq_ops, d->irq,
                                      my_irq_cb, d);
    /* ... provide/set ntfn ...
     * sel4platsupport_irq_wait(&d->io_ops.irq_ops, ntfn_id, MASK, NULL);
     */
    (void) irq_id;
}
#endif
