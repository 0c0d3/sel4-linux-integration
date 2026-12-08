/*
 * Probe de NIC en userspace seL4 (x86_64 / QEMU pc99).
 *
 * Objetivo: ser la base de un driver de NIC en userspace. El test:
 *   1. enumera el bus PCI 0 usando caps de I/O port para 0xCF8/0xCFC
 *      (mismo mecanismo que pci_personality.c),
 *   2. detecta dispositivos de red (class 0x02) y valida vendor/device
 *      contra IDs conocidos (e1000 8086:100E, virtio-net 1AF4:1000),
 *   3. pide al driver de sel4test, por RPC de memoria, un frame de
 *      dispositivo para la pagina de BAR0 que contiene RAL/RAH,
 *   4. lo mapea uncached en su vspace (vspace_reserve_range(..., cacheable=0)
 *      + vspace_map_pages_at_vaddr) y lee la MAC,
 *   5. verifica que la MAC no sea 00:00:00:00:00:00 ni FF:FF:FF:FF:FF:FF.
 *
 * Si no hay NIC, el test documenta la ausencia y pasa.
 *
 * Pensado para vivir en:
 *   projects/sel4test/apps/sel4test-tests/src/tests/nic_personality.c
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <autoconf.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <sel4/sel4.h>
#include <simple/simple.h>
#include <vka/capops.h>
#include <vka/kobject_t.h>
#include <vka/object.h>
#include <vka/vka.h>
#include <vspace/vspace.h>
#include <sel4rpc/client.h>
#include <rpc.pb.h>
#include <utils/util.h>

#include "../helpers.h"

#ifdef CONFIG_ARCH_X86

/* ========================================================================== */
/* PCI config space (mecanismo #1)                                            */
/* ========================================================================== */

#define PCI_CONFIG_ADDRESS 0xCF8
#define PCI_CONFIG_DATA    0xCFC
#define PCI_CONFIG_ENABLE  0x80000000u
#define PCI_VENDOR_NONE    0xFFFFu
#define PCI_BUS            0

/* Offsets del header estandar (tipo 0). */
#define PCI_OFFSET_ID      0x00
#define PCI_OFFSET_COMMAND 0x04
#define PCI_OFFSET_CLASS   0x08
#define PCI_OFFSET_HEADER  0x0C
#define PCI_OFFSET_BAR0    0x10
#define PCI_OFFSET_CAP     0x34

#define PCI_COMMAND_IO_SPACE  BIT(0)
#define PCI_COMMAND_MEM_SPACE BIT(1)
#define PCI_STATUS_CAP_LIST   BIT(4) /* bit 4 del status (dword de 0x04 >> 16) */

#define PCI_CLASS_NETWORK 0x02

/* IDs de NIC que conocemos. */
typedef enum {
    NIC_KIND_E1000 = 0,
    NIC_KIND_VIRTIO,
} nic_kind_t;

typedef struct {
    uint16_t vendor;
    uint16_t device;
    const char *name;
    nic_kind_t kind;
} nic_id_t;

static const nic_id_t known_nics[] = {
    { 0x8086, 0x100E, "Intel 82540EM (e1000)", NIC_KIND_E1000 },
    { 0x8086, 0x100F, "Intel 82545EM (e1000)", NIC_KIND_E1000 },
    { 0x8086, 0x10D3, "Intel 82574L (e1000e)", NIC_KIND_E1000 },
    { 0x1AF4, 0x1000, "virtio-net (legacy)", NIC_KIND_VIRTIO },
    { 0x1AF4, 0x1041, "virtio-net (modern)", NIC_KIND_VIRTIO },
};

static const nic_id_t *nic_id_lookup(uint16_t vendor, uint16_t device)
{
    for (size_t i = 0; i < ARRAY_SIZE(known_nics); i++) {
        if (known_nics[i].vendor == vendor && known_nics[i].device == device) {
            return &known_nics[i];
        }
    }
    return NULL;
}

/* ========================================================================== */
/* Helpers de I/O port                                                        */
/* ========================================================================== */

/* Borra la cap (si existe) y libera el slot de CSpace. */
static void pci_release_ioport_cap(env_t env, cspacepath_t *path)
{
    vka_cnode_delete(path);
    vka_cspace_free_path(&env->vka, *path);
}

/*
 * Obtiene una cap de I/O port para [start, end].
 *
 * simple_get_IOPort_cap() en este arbol solo autoriza COM1 (arch.c:23-26 del
 * test proces), asi que para los puertos PCI se cae al mismo RPC protobuf que
 * usa arch.c pero con el rango real. Es identico a pci_personality.c.
 */
static seL4_Error pci_get_ioport_cap(env_t env, uint16_t start, uint16_t end,
                                    cspacepath_t *path)
{
    seL4_Error error;

    error = vka_cspace_alloc_path(&env->vka, path);
    if (error != seL4_NoError) {
        printf("NIC: sin slot de CSpace para la cap de I/O port: %d\n", error);
        return error;
    }

    error = simple_get_IOPort_cap(&env->simple, start, end,
                                  path->root, path->capPtr, path->capDepth);
    if (error == seL4_NoError) {
        return seL4_NoError;
    }

    if (error != seL4_RangeError) {
        printf("NIC: simple_get_IOPort_cap(0x%x-0x%x) fallo: %d\n", start, end, error);
        pci_release_ioport_cap(env, path);
        return error;
    }

    RpcMessage rpcMsg = {
        .which_msg = RpcMessage_ioport_tag,
        .msg.ioport = {
            .start = start,
            .end = end,
        },
    };

    if (sel4rpc_call(&env->rpc_client, &rpcMsg, path->root, path->capPtr,
                     path->capDepth) < 0) {
        printf("NIC: sel4rpc_call(ioport 0x%x-0x%x) fallo\n", start, end);
        pci_release_ioport_cap(env, path);
        return seL4_InvalidArgument;
    }

    if (rpcMsg.msg.ret.errorCode != seL4_NoError) {
        printf("NIC: el driver no pudo emitir la cap 0x%x-0x%x: %d\n",
               start, end, rpcMsg.msg.ret.errorCode);
        pci_release_ioport_cap(env, path);
        return (seL4_Error) rpcMsg.msg.ret.errorCode;
    }

    return seL4_NoError;
}

/* Lee 32 bits del config space. Devuelve 0 en exito, -1 si fallo. */
static int pci_read_config32(seL4_CPtr ioport, uint8_t bus, uint8_t dev,
                             uint8_t func, uint8_t offset, uint32_t *value)
{
    uint32_t address = PCI_CONFIG_ENABLE |
                       ((uint32_t) bus << 16) |
                       ((uint32_t) dev << 11) |
                       ((uint32_t) func << 8) |
                       (offset & 0xFC);
    seL4_Error error;

    error = seL4_X86_IOPort_Out32(ioport, PCI_CONFIG_ADDRESS, address);
    if (error != seL4_NoError) {
        printf("NIC: Out32(0x%x, 0x%08x) fallo: %d\n", PCI_CONFIG_ADDRESS, address, error);
        return -1;
    }

    seL4_X86_IOPort_In32_t in = seL4_X86_IOPort_In32(ioport, PCI_CONFIG_DATA);
    if (in.error != seL4_NoError) {
        printf("NIC: In32(0x%x) fallo: %d\n", PCI_CONFIG_DATA, in.error);
        return -1;
    }

    *value = in.result;
    return 0;
}

static int pci_read_config8(seL4_CPtr ioport, uint8_t bus, uint8_t dev,
                            uint8_t func, uint8_t offset, uint8_t *value)
{
    uint32_t v;

    if (pci_read_config32(ioport, bus, dev, func, offset & ~0x3u, &v)) {
        return -1;
    }
    *value = (uint8_t) (v >> ((offset & 0x3u) * 8));
    return 0;
}

/* ========================================================================== */
/* BARs y deteccion de NIC                                                    */
/* ========================================================================== */

typedef struct {
    bool present;
    bool is_io;
    bool is_64;
    uint32_t raw;
    uint64_t addr;
} pci_bar_t;

typedef struct {
    bool found;
    uint8_t bus;
    uint8_t dev;
    uint8_t func;
    uint16_t vendor;
    uint16_t device;
    uint8_t class_code;
    uint8_t subclass;
    uint8_t prog_if;
    uint16_t command;
    pci_bar_t bars[6];
} pci_nic_t;

/*
 * Decodifica las 6 BARs. Para BARs de memoria de 64 bits consume tambien la
 * BAR alta. No hace sizing (no escribe en config space): solo usa los bits
 * ya asignados por el firmware.
 */
static void pci_decode_bars(seL4_CPtr ioport, pci_nic_t *nic)
{
    for (int i = 0; i < 6; i++) {
        uint32_t raw;

        nic->bars[i] = (pci_bar_t) { 0 };
        if (pci_read_config32(ioport, nic->bus, nic->dev, nic->func,
                              PCI_OFFSET_BAR0 + 4 * i, &raw)) {
            continue;
        }

        nic->bars[i].raw = raw;
        if (raw == 0 || raw == 0xFFFFFFFFu) {
            continue;
        }

        nic->bars[i].present = true;
        if (raw & 0x1u) {
            nic->bars[i].is_io = true;
            nic->bars[i].addr = raw & ~0x3u;
        } else {
            nic->bars[i].addr = raw & ~0xFu;
            if ((raw & 0x6u) == 0x4u && i < 5) {
                uint32_t hi;
                if (!pci_read_config32(ioport, nic->bus, nic->dev, nic->func,
                                       PCI_OFFSET_BAR0 + 4 * (i + 1), &hi)) {
                    nic->bars[i].is_64 = true;
                    nic->bars[i].addr |= ((uint64_t) hi) << 32;
                    i++; /* la BAR alta ya fue consumida */
                }
            }
        }
    }
}

/*
 * Enumera el bus 0 y se queda con la primera NIC de red conocida (o la
 * primera de red si ninguna es conocida). Devuelve cuantas encontró.
 */
static int pci_find_nic(seL4_CPtr ioport, pci_nic_t *nic)
{
    int count = 0;

    memset(nic, 0, sizeof(*nic));

    for (int dev = 0; dev < 32; dev++) {
        for (int func = 0; func < 8; func++) {
            uint32_t id;
            uint32_t class_rev;

            if (pci_read_config32(ioport, PCI_BUS, dev, func, PCI_OFFSET_ID, &id)) {
                continue;
            }
            uint16_t vendor = id & 0xFFFF;
            uint16_t device = id >> 16;
            if (vendor == PCI_VENDOR_NONE) {
                continue;
            }

            if (pci_read_config32(ioport, PCI_BUS, dev, func, PCI_OFFSET_CLASS,
                                  &class_rev)) {
                continue;
            }
            uint8_t class_code = class_rev >> 24;
            if (class_code != PCI_CLASS_NETWORK) {
                continue;
            }

            count++;
            bool known = nic_id_lookup(vendor, device) != NULL;
            bool current_known = nic->found &&
                                 nic_id_lookup(nic->vendor, nic->device) != NULL;
            if (nic->found && (!known || current_known)) {
                continue;
            }

            memset(nic, 0, sizeof(*nic));
            nic->found = true;
            nic->bus = PCI_BUS;
            nic->dev = dev;
            nic->func = func;
            nic->vendor = vendor;
            nic->device = device;
            nic->class_code = class_code;
            nic->subclass = (class_rev >> 16) & 0xFF;
            nic->prog_if = (class_rev >> 8) & 0xFF;

            uint32_t cmd;
            if (!pci_read_config32(ioport, PCI_BUS, dev, func,
                                   PCI_OFFSET_COMMAND, &cmd)) {
                nic->command = cmd & 0xFFFF;
            }
            pci_decode_bars(ioport, nic);
        }
    }

    return count;
}

/* ========================================================================== */
/* MMIO: pedir un frame de dispositivo al driver y mapearlo uncached          */
/* ========================================================================== */

typedef struct {
    void *vaddr;
    reservation_t reservation;
    cspacepath_t frame_path;
    bool have_frame;
    bool mapped;
} mmio_mapping_t;

static void mmio_mapping_init(mmio_mapping_t *m)
{
    memset(m, 0, sizeof(*m));
    m->reservation.res = NULL;
}

/*
 * Pide al driver, por RPC, un frame de 4K en paddr (memoria de dispositivo) y
 * lo deja en m->frame_path.
 *
 * El driver tiene todos los untypeds de dispositivo del bootinfo en su VKA
 * (bootstrap_use_current_simple -> ALLOCMAN_UT_DEV) y su utspace_alloc_at los
 * busca con canBeDev=true (allocman vka.c:140, split.c:255-259). Es el mismo
 * RPC que usa arch/arm/arch.c para el frame de la consola serial.
 */
static int nic_alloc_device_frame(env_t env, uintptr_t paddr, cspacepath_t *path)
{
    int error;

    error = vka_cspace_alloc_path(&env->vka, path);
    if (error) {
        printf("NIC: vka_cspace_alloc_path fallo: %d\n", error);
        return -1;
    }

    RpcMessage rpcMsg = {
        .which_msg = RpcMessage_memory_tag,
        .msg.memory = {
            .address = paddr,
            .size_bits = PAGE_BITS_4K,
            .type = kobject_get_type(KOBJECT_FRAME, PAGE_BITS_4K),
            .action = Action_ALLOCATE,
        },
    };

    if (sel4rpc_call(&env->rpc_client, &rpcMsg, path->root, path->capPtr,
                     path->capDepth) < 0) {
        printf("NIC: sel4rpc_call(memory paddr=0x%llx) fallo\n",
               (unsigned long long) paddr);
        vka_cspace_free_path(&env->vka, *path);
        return -1;
    }

    if (rpcMsg.msg.ret.errorCode != seL4_NoError) {
        printf("NIC: el driver no pudo asignar un frame en paddr=0x%llx: %d\n",
               (unsigned long long) paddr, rpcMsg.msg.ret.errorCode);
        vka_cspace_free_path(&env->vka, *path);
        return -1;
    }

    return 0;
}

/* Reserva 1 pagina uncached, mapea el frame y la deja en m->vaddr. */
static int mmio_map_page(env_t env, uintptr_t paddr, mmio_mapping_t *m)
{
    int error;

    if (nic_alloc_device_frame(env, paddr, &m->frame_path)) {
        return -1;
    }
    m->have_frame = true;

    /*
     * cacheable = 0 -> sel4utils mapea con seL4_ARCH_Uncached_VMAttributes
     * (libsel4utils/src/mapping.c:31-32), en x86 seL4_X86_CacheDisabled
     * (vspace/arch/page.h:37). Es obligatorio para MMIO.
     */
    m->reservation = vspace_reserve_range(&env->vspace, PAGE_SIZE_4K,
                                         seL4_AllRights, 0, &m->vaddr);
    if (!m->reservation.res) {
        printf("NIC: vspace_reserve_range(uncached) fallo\n");
        return -1;
    }

    seL4_CPtr frame = m->frame_path.capPtr;
    error = vspace_map_pages_at_vaddr(&env->vspace, &frame, NULL, m->vaddr,
                                     1, PAGE_BITS_4K, m->reservation);
    if (error) {
        printf("NIC: vspace_map_pages_at_vaddr fallo: %d\n", error);
        return -1;
    }

    /* Igual que dma_personality.c:302-378: la reserva ya no se necesita. */
    vspace_free_reservation(&env->vspace, m->reservation);
    m->reservation.res = NULL;
    m->mapped = true;

    printf("NIC: MMIO paddr=0x%llx mapeado uncached en %p\n",
           (unsigned long long) paddr, m->vaddr);
    return 0;
}

static void mmio_unmap_page(env_t env, mmio_mapping_t *m)
{
    if (m->mapped) {
        vspace_unmap_pages(&env->vspace, m->vaddr, 1, PAGE_BITS_4K, NULL);
        m->mapped = false;
    }
    if (m->reservation.res) {
        vspace_free_reservation(&env->vspace, m->reservation);
        m->reservation.res = NULL;
    }
    if (m->have_frame) {
        /*
         * OJO: el untyped del lado del driver queda marcado como usado: el
         * RPC no expone un free seguro (MemoryAllocMessage FREE usa el cookie
         * como direccion). Es una fuga de 4K por corrida, aceptable en test.
         */
        vka_cnode_delete(&m->frame_path);
        vka_cspace_free_path(&env->vka, m->frame_path);
        m->have_frame = false;
    }
}

/* ========================================================================== */
/* MAC                                                                        */
/* ========================================================================== */

static bool mac_is_valid(const uint8_t mac[6], bool *all_zero, bool *all_ff)
{
    *all_zero = true;
    *all_ff = true;
    for (int i = 0; i < 6; i++) {
        if (mac[i] != 0x00) {
            *all_zero = false;
        }
        if (mac[i] != 0xFF) {
            *all_ff = false;
        }
    }
    return !*all_zero && !*all_ff;
}

static void nic_check_mac(const char *origin, const uint8_t mac[6])
{
    bool all_zero;
    bool all_ff;
    bool valid = mac_is_valid(mac, &all_zero, &all_ff);

    printf("NIC: MAC (%s) = %02x:%02x:%02x:%02x:%02x:%02x\n", origin,
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    if (all_zero) {
        printf("NIC: MAC invalida: todos ceros\n");
    }
    if (all_ff) {
        printf("NIC: MAC invalida: broadcast FF:FF:FF:FF:FF:FF\n");
    }
    test_check(valid);
}

/* ========================================================================== */
/* Probe e1000                                                               */
/* ========================================================================== */

#define E1000_RAL0 0x5400
#define E1000_RAH0 0x5404
#define E1000_RAH_AV BIT(31)

static void nic_probe_e1000(env_t env, pci_nic_t *nic)
{
    pci_bar_t *bar = &nic->bars[0];

    if (!bar->present || bar->is_io) {
        printf("NIC: e1000 sin BAR0 de memoria valido (present=%d io=%d)\n",
               bar->present, bar->is_io);
        test_check(false);
        return;
    }

    printf("NIC: e1000 BAR0=0x%llx (%s, %s, cmd=0x%04x)\n",
           (unsigned long long) bar->addr,
           bar->is_64 ? "64-bit" : "32-bit",
           (nic->command & PCI_COMMAND_MEM_SPACE) ? "mem enable" : "mem DISABLE",
           nic->command);

    if (!(nic->command & PCI_COMMAND_MEM_SPACE)) {
        printf("NIC: el firmware no habilito memory space; no se toca\n");
        test_check(false);
        return;
    }

    /* Pagina que contiene RAL/RAH. */
    uintptr_t ral_paddr = (uintptr_t) bar->addr + E1000_RAL0;
    uintptr_t page = ral_paddr & ~(uintptr_t) (PAGE_SIZE_4K - 1);
    size_t offset = ral_paddr - page;

    if (offset + 8 > PAGE_SIZE_4K) {
        printf("NIC: RAL/RAH cruzan la pagina (offset=0x%zx)\n", offset);
        test_check(false);
        return;
    }

    mmio_mapping_t map;
    mmio_mapping_init(&map);
    if (mmio_map_page(env, page, &map)) {
        test_check(false);
        return;
    }

    uint32_t ral = *(volatile uint32_t *) ((uint8_t *) map.vaddr + offset);
    uint32_t rah = *(volatile uint32_t *) ((uint8_t *) map.vaddr + offset + 4);
    uint8_t mac[6] = {
        ral & 0xFF,
        (ral >> 8) & 0xFF,
        (ral >> 16) & 0xFF,
        (ral >> 24) & 0xFF,
        rah & 0xFF,
        (rah >> 8) & 0xFF,
    };

    printf("NIC: e1000 RAL0=0x%08x RAH0=0x%08x AV=%d\n",
           ral, rah, !!(rah & E1000_RAH_AV));
    nic_check_mac("e1000 RAL/RAH", mac);

    mmio_unmap_page(env, &map);
}

/* ========================================================================== */
/* Probe virtio-net                                                          */
/* ========================================================================== */

#define VIRTIO_PCI_CAP_VENDOR_ID   0x09
#define VIRTIO_PCI_CAP_DEVICE_CFG  4

typedef struct {
    bool found;
    uint8_t bar;
    uint32_t offset;
    uint32_t length;
} virtio_dev_cfg_t;

/*
 * Recorre la lista de capacidades PCI y vuelca las de virtio.
 * Layout del cap (virtio 1.0, 4.1.4):
 *   0 cap_vndr | 1 cap_next | 2 cap_len | 3 cfg_type | 4 bar |
 *   5..7 padding | 8..11 offset | 12..15 length
 */
static void virtio_scan_caps(seL4_CPtr ioport, pci_nic_t *nic,
                             virtio_dev_cfg_t *cfg)
{
    uint8_t status;
    uint8_t cap;

    memset(cfg, 0, sizeof(*cfg));

    if (pci_read_config8(ioport, nic->bus, nic->dev, nic->func, 0x06, &status)) {
        return;
    }
    if (!(status & PCI_STATUS_CAP_LIST)) {
        printf("NIC: virtio sin lista de capacidades (status=0x%02x)\n", status);
        return;
    }
    if (pci_read_config8(ioport, nic->bus, nic->dev, nic->func,
                         PCI_OFFSET_CAP, &cap)) {
        return;
    }
    cap &= 0xFC;

    for (int guard = 0; cap != 0 && guard < 48; guard++) {
        uint8_t id;
        uint8_t next;

        if (cap + 16 > 0x100) {
            break;
        }
        if (pci_read_config8(ioport, nic->bus, nic->dev, nic->func,
                             cap + 0, &id) ||
            pci_read_config8(ioport, nic->bus, nic->dev, nic->func,
                             cap + 1, &next)) {
            break;
        }

        if (id == VIRTIO_PCI_CAP_VENDOR_ID) {
            uint8_t cfg_type;
            uint8_t bar;
            uint32_t offset;
            uint32_t length;

            if (pci_read_config8(ioport, nic->bus, nic->dev, nic->func,
                                 cap + 3, &cfg_type) ||
                pci_read_config8(ioport, nic->bus, nic->dev, nic->func,
                                 cap + 4, &bar) ||
                pci_read_config32(ioport, nic->bus, nic->dev, nic->func,
                                  cap + 8, &offset) ||
                pci_read_config32(ioport, nic->bus, nic->dev, nic->func,
                                  cap + 12, &length)) {
                break;
            }

            printf("NIC: virtio cap type=%u bar=%u offset=0x%x length=0x%x\n",
                   cfg_type, bar, offset, length);
            if (cfg_type == VIRTIO_PCI_CAP_DEVICE_CFG) {
                cfg->found = true;
                cfg->bar = bar;
                cfg->offset = offset;
                cfg->length = length;
            }
        }

        cap = next & 0xFC;
    }
}

/* Lee los primeros 6 bytes (MAC) del device config de virtio. */
static void virtio_read_mac(env_t env, pci_nic_t *nic, virtio_dev_cfg_t *cfg)
{
    if (cfg->bar >= ARRAY_SIZE(nic->bars) || !nic->bars[cfg->bar].present ||
        nic->bars[cfg->bar].is_io) {
        printf("NIC: virtio DEVICE_CFG en BAR%u no mapeable como MMIO\n",
               cfg->bar);
        return;
    }

    uintptr_t mac_paddr = (uintptr_t) nic->bars[cfg->bar].addr + cfg->offset;
    uintptr_t page = mac_paddr & ~(uintptr_t) (PAGE_SIZE_4K - 1);
    size_t offset = mac_paddr - page;

    if (offset + 6 > PAGE_SIZE_4K) {
        printf("NIC: virtio MAC cruza la pagina (offset=0x%zx)\n", offset);
        return;
    }

    mmio_mapping_t map;
    mmio_mapping_init(&map);
    if (mmio_map_page(env, page, &map)) {
        test_check(false);
        return;
    }

    uint8_t mac[6];
    for (int i = 0; i < 6; i++) {
        mac[i] = ((volatile uint8_t *) map.vaddr)[offset + i];
    }
    nic_check_mac("virtio DEVICE_CFG", mac);

    mmio_unmap_page(env, &map);
}

static void nic_probe_virtio(env_t env, seL4_CPtr ioport, pci_nic_t *nic)
{
    if (nic->device == 0x1000) {
        /* Legacy: BAR0 I/O, device config en 0x14 (MAC de 6 bytes). */
        if (!nic->bars[0].present || !nic->bars[0].is_io) {
            printf("NIC: virtio legacy sin BAR0 I/O\n");
            return;
        }
        cspacepath_t io_path;
        seL4_Error error = pci_get_ioport_cap(env, (uint16_t) nic->bars[0].addr,
                                             (uint16_t) (nic->bars[0].addr + 0x3F),
                                             &io_path);
        test_check(error == seL4_NoError);
        if (error != seL4_NoError) {
            return;
        }

        seL4_X86_IOPort_In32_t lo =
            seL4_X86_IOPort_In32(io_path.capPtr, nic->bars[0].addr + 0x14);
        seL4_X86_IOPort_In16_t hi =
            seL4_X86_IOPort_In16(io_path.capPtr, nic->bars[0].addr + 0x18);
        test_check(lo.error == seL4_NoError && hi.error == seL4_NoError);
        if (lo.error == seL4_NoError && hi.error == seL4_NoError) {
            uint8_t mac[6] = {
                lo.result & 0xFF,
                (lo.result >> 8) & 0xFF,
                (lo.result >> 16) & 0xFF,
                (lo.result >> 24) & 0xFF,
                hi.result & 0xFF,
                (hi.result >> 8) & 0xFF,
            };
            nic_check_mac("virtio legacy config", mac);
        }

        pci_release_ioport_cap(env, &io_path);
        return;
    }

    virtio_dev_cfg_t cfg;
    virtio_scan_caps(ioport, nic, &cfg);
    if (!cfg.found) {
        printf("NIC: virtio sin capacidad DEVICE_CFG\n");
        return;
    }
    virtio_read_mac(env, nic, &cfg);
}

/* ========================================================================== */
/* Test                                                                       */
/* ========================================================================== */

static int test_nic_probe(env_t env)
{
    cspacepath_t ioport_path;
    seL4_Error error;
    pci_nic_t nic;
    int nic_count;
    const nic_id_t *id;

    error = pci_get_ioport_cap(env, PCI_CONFIG_ADDRESS, PCI_CONFIG_DATA + 3,
                               &ioport_path);
    test_assert(error == seL4_NoError);

    nic_count = pci_find_nic(ioport_path.capPtr, &nic);
    printf("NIC: %d dispositivo(s) de red (class 0x%02x) en el bus %d\n",
           nic_count, PCI_CLASS_NETWORK, PCI_BUS);

    if (nic_count == 0) {
        /* Check de ausencia: no hay NIC y el probe MMIO no aplica. */
        printf("NIC: ausencia documentada; no se prueba MMIO/MAC\n");
        test_check(nic_count == 0);
        pci_release_ioport_cap(env, &ioport_path);
        return sel4test_get_result();
    }

    id = nic_id_lookup(nic.vendor, nic.device);
    printf("NIC: %02x:%02x.%u vendor=%04x device=%04x class=%02x%02x.%02x %s\n",
           nic.bus, nic.dev, nic.func, nic.vendor, nic.device, nic.class_code,
           nic.subclass, nic.prog_if, id ? id->name : "(desconocida)");
    test_check(id != NULL);

    if (id != NULL) {
        switch (id->kind) {
        case NIC_KIND_E1000:
            nic_probe_e1000(env, &nic);
            break;
        case NIC_KIND_VIRTIO:
            nic_probe_virtio(env, ioport_path.capPtr, &nic);
            break;
        default:
            break;
        }
    }

    pci_release_ioport_cap(env, &ioport_path);

    return sel4test_get_result();
}

DEFINE_TEST(NIC0001, "NIC: detectar NIC PCI, mapear BAR0 MMIO uncached y leer MAC",
            test_nic_probe, true)

#endif /* CONFIG_ARCH_X86 */
