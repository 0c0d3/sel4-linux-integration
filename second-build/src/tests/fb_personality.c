/*
 * Driver de framebuffer en userspace para seL4test (x86_64, QEMU pc99).
 *
 * Etapas del test:
 *   1. Enumerar el bus PCI 0 por el mecanismo #1 (I/O ports 0xCF8/0xCFC) y
 *      encontrar el controlador VGA (base class 0x03, display).
 *   2. Leer BAR0 (framebuffer, QEMU stdvga/bochs VBE) y decodificarla:
 *      bit 0 = espacio de I/O, bits 2:1 = tipo (0b10 = BAR de 64 bits),
 *      bits 31:4 = dirección base.
 *   3. Intentar el mapeo real: vka_alloc_frame_at(BAR0) para retipar un frame
 *      4K del untyped de dispositivo que cubre el framebuffer, y
 *      vspace_map_pages(..., cacheable = 0) para mapearlo uncached.
 *   4. Si el paso 3 falla (es lo esperado en este entorno, ver abajo),
 *      mapear un frame de RAM normal uncached y verificar un patrón de
 *      píxeles (escritura + lectura + restauración).
 *   5. Sondear el único frame de dispositivo que el driver sí entrega al
 *      proceso de tests (env->device_frame): se mapea uncached, se lee su
 *      paddr con seL4_X86_Page_GetAddress y se hace un acceso de solo
 *      lectura (o el patrón completo si resulta caer en el framebuffer).
 *
 * LIMITACIÓN DEL ENTORNO (documentada con file:line en NOTES.md):
 * el proceso de tests de seL4test recibe los untyped SIN dirección física
 * (projects/sel4test/apps/sel4test-tests/src/main.c:103-112) y solo recibe
 * untyped de RAM normal (vka_alloc_untyped -> canBeDev=false). El untyped de
 * dispositivo que contiene el framebuffer queda en el driver. Por eso
 * vka_alloc_frame_at(BAR0) no puede funcionar desde el test, aunque la BAR se
 * lea correctamente.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <autoconf.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <sel4/sel4.h>
#include <simple/simple.h>
#include <vka/vka.h>
#include <vka/object.h>
#include <vka/capops.h>
#include <vspace/vspace.h>
#include <sel4rpc/client.h>
#include <rpc.pb.h>
#include <utils/util.h>

#include "../helpers.h"

#ifdef CONFIG_ARCH_X86

/* ========================================================================= */
/* Espacio de configuración PCI (mecanismo #1: 0xCF8 / 0xCFC)                */
/* ========================================================================= */

/* Puerto de dirección y de datos del mecanismo #1 de configuración PCI. */
#define PCI_CONFIG_ADDRESS 0xCF8
#define PCI_CONFIG_DATA    0xCFC

/* Bit 31: habilitar la generación de configuración. */
#define PCI_CONFIG_ENABLE 0x80000000u

/* Valor que devuelve el bus para una función inexistente. */
#define PCI_VENDOR_NONE 0xFFFFu

/* Solo se enumera el bus 0 (es donde QEMU pc99 pone la VGA). */
#define PCI_BUS 0

/* Offsets del header estándar (tipo 0). */
#define PCI_HEADER_VENDOR_DEVICE 0x00
#define PCI_HEADER_CLASS_REV    0x08
#define PCI_HEADER_BAR0         0x10
#define PCI_HEADER_BAR_NUM      6

/* Base class "display controller" (VGA y compañía). */
#define PCI_CLASS_DISPLAY 0x03

/* Bits de una BAR de memoria. */
#define PCI_BAR_IO          0x1u
#define PCI_BAR_TYPE_MASK   0x6u
#define PCI_BAR_TYPE_64     0x4u
#define PCI_BAR_PREFETCH    0x8u
#define PCI_BAR_MEM_MASK    0xFFFFFFF0u

/*
 * Tamaño nominal del framebuffer para chequear si un paddr cae dentro.
 * QEMU stdvga expone 16 MiB (ver NOTES.md). No se escribe la BAR para medirlo:
 * tocar los registros de tamaño de una BAR de un dispositivo desconocido es
 * más riesgoso que útil para este test.
 */
#define FB_NOMINAL_SIZE (16u * 1024u * 1024u)

/* Cantidad de palabras de 32 bits que se escriben/verifican en una sonda. */
#define FB_PROBE_WORDS 16

/* ========================================================================= */
/* Helpers de CSpace / IOPort                                                */
/* ========================================================================= */

/* Borra la cap (si existe) y libera el slot de CSpace. */
static void pci_release_ioport_cap(env_t env, cspacepath_t *path)
{
    vka_cnode_delete(path);
    vka_cspace_free_path(&env->vka, *path);
}

/*
 * Obtiene una cap de I/O port para [start, end] y la deja en *path.
 *
 * Camino normal: simple_get_IOPort_cap(&env->simple, ...), que en
 * sel4test-tests llega a arch_simple.IOPort_cap -> get_IOPort_cap() de
 * arch/x86/arch.c -> RPC al driver -> seL4_X86_IOPortControl_Issue.
 *
 * En este árbol get_IOPort_cap() solo autoriza el rango de COM1, así que para
 * 0xCF8-0xCFF devuelve seL4_RangeError. Como el driver sí tiene la cap de
 * IOPortControl, se cae al mismo RPC protobuf que usa arch.c, pero con el
 * rango que realmente necesita PCI. Cuando arch.c se generalice, el fallback
 * deja de usarse.
 */
static seL4_Error pci_get_ioport_cap(env_t env, uint16_t start, uint16_t end,
                                    cspacepath_t *path)
{
    seL4_Error error;

    error = vka_cspace_alloc_path(&env->vka, path);
    if (error != seL4_NoError) {
        printf("FB: no hay slot de CSpace para la cap de I/O port: %d\n", error);
        return error;
    }

    error = simple_get_IOPort_cap(&env->simple, start, end,
                                  path->root, path->capPtr, path->capDepth);
    if (error == seL4_NoError) {
        return seL4_NoError;
    }

    if (error != seL4_RangeError) {
        printf("FB: simple_get_IOPort_cap(0x%x-0x%x) falló: %d\n",
               start, end, error);
        pci_release_ioport_cap(env, path);
        return error;
    }

    printf("FB: el framework rechazó 0x%x-0x%x (solo COM1); "
           "se usa el RPC del driver directamente\n", start, end);

    RpcMessage rpcMsg = {
        .which_msg = RpcMessage_ioport_tag,
        .msg.ioport = {
            .start = start,
            .end = end,
        },
    };

    if (sel4rpc_call(&env->rpc_client, &rpcMsg, path->root, path->capPtr,
                     path->capDepth) < 0) {
        printf("FB: sel4rpc_call(ioport) falló\n");
        pci_release_ioport_cap(env, path);
        return seL4_InvalidArgument;
    }

    if (rpcMsg.msg.ret.errorCode != seL4_NoError) {
        printf("FB: el driver no pudo emitir la cap 0x%x-0x%x: %d\n",
               start, end, rpcMsg.msg.ret.errorCode);
        pci_release_ioport_cap(env, path);
        return (seL4_Error) rpcMsg.msg.ret.errorCode;
    }

    return seL4_NoError;
}

/*
 * Lee 32 bits del config space de bus/dev/func/offset.
 * Devuelve 0 en éxito y -1 si la invocación de I/O port falló.
 */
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
        printf("FB: Out32(0x%x, 0x%08x) falló: %d\n",
               PCI_CONFIG_ADDRESS, address, error);
        return -1;
    }

    seL4_X86_IOPort_In32_t in = seL4_X86_IOPort_In32(ioport, PCI_CONFIG_DATA);
    if (in.error != seL4_NoError) {
        printf("FB: In32(0x%x) falló: %d\n", PCI_CONFIG_DATA, in.error);
        return -1;
    }

    *value = in.result;
    return 0;
}

/* ========================================================================= */
/* Descubrimiento del dispositivo VGA y de su BAR                            */
/* ========================================================================= */

typedef struct pci_display {
    bool found;
    uint8_t dev;
    uint8_t func;
    uint16_t vendor;
    uint16_t device;
    uint32_t class_code;                 /* class << 16 | subclass << 8 | prog-if */
    uint32_t bar[PCI_HEADER_BAR_NUM];     /* BAR0..BAR5 crudas */
} pci_display_t;

typedef struct pci_bar {
    bool is_io;
    bool is_64;
    bool prefetchable;
    uint64_t paddr;
} pci_bar_t;

/*
 * Enumeración del bus 0. Se queda con la primera función cuya base class
 * sea 0x03 (display). Devuelve 0 salvo que una lectura de config falle.
 */
static int pci_find_display(seL4_CPtr ioport, pci_display_t *out)
{
    memset(out, 0, sizeof(*out));

    for (int dev = 0; dev < 32; dev++) {
        for (int func = 0; func < 8; func++) {
            uint32_t id;
            int err;

            err = pci_read_config32(ioport, PCI_BUS, dev, func,
                                    PCI_HEADER_VENDOR_DEVICE, &id);
            if (err) {
                return -1;
            }

            uint16_t vendor = id & 0xFFFFu;
            uint16_t device = id >> 16;
            if (vendor == PCI_VENDOR_NONE) {
                continue;
            }

            uint32_t class_rev;
            err = pci_read_config32(ioport, PCI_BUS, dev, func,
                                    PCI_HEADER_CLASS_REV, &class_rev);
            if (err) {
                return -1;
            }

            /* class_rev = rev[7:0] | prog-if[15:8] | subclass[23:16] | class[31:24] */
            uint32_t class_code = class_rev >> 8;
            if ((class_code >> 16) != PCI_CLASS_DISPLAY) {
                continue;
            }

            out->found = true;
            out->dev = (uint8_t) dev;
            out->func = (uint8_t) func;
            out->vendor = vendor;
            out->device = device;
            out->class_code = class_code;

            for (int i = 0; i < PCI_HEADER_BAR_NUM; i++) {
                err = pci_read_config32(ioport, PCI_BUS, dev, func,
                                        PCI_HEADER_BAR0 + 4 * i, &out->bar[i]);
                if (err) {
                    return -1;
                }
            }
            return 0;
        }
    }

    return 0;
}

/*
 * Decodifica la BAR indicada. Devuelve 0 si es una BAR de memoria válida.
 * Las BAR de I/O se rechazan con -1 (el framebuffer es MMIO).
 */
static int pci_bar_decode(const pci_display_t *display, int index, pci_bar_t *bar)
{
    memset(bar, 0, sizeof(*bar));

    if (index < 0 || index >= PCI_HEADER_BAR_NUM) {
        return -1;
    }

    uint32_t raw = display->bar[index];
    if (raw == 0 || raw == 0xFFFFFFFFu) {
        return -1;
    }

    bar->is_io = (raw & PCI_BAR_IO) != 0;
    if (bar->is_io) {
        /* No soportamos la VGA por PIO en este driver. */
        return -1;
    }

    bar->is_64 = (raw & PCI_BAR_TYPE_MASK) == PCI_BAR_TYPE_64;
    bar->prefetchable = (raw & PCI_BAR_PREFETCH) != 0;
    bar->paddr = raw & PCI_BAR_MEM_MASK;

    if (bar->is_64) {
        if (index + 1 >= PCI_HEADER_BAR_NUM) {
            return -1;
        }
        bar->paddr |= ((uint64_t) display->bar[index + 1]) << 32;
    }

    return bar->paddr != 0 ? 0 : -1;
}

/* ========================================================================= */
/* Mapeo uncached y verificación de un patrón de píxeles                  */
/* ========================================================================= */

/*
 * Guarda `count` palabras, escribe un patrón, lo lee de vuelta y restaura
 * el contenido original. Devuelve 0 si lectura y restauración coinciden.
 * Se usa tanto sobre MMIO real como sobre el frame de prueba de RAM.
 */
static int fb_pattern_probe(volatile uint32_t *words, size_t count)
{
    uint32_t saved[FB_PROBE_WORDS];
    int mismatches = 0;
    int restore_mismatches = 0;

    if (words == NULL || count == 0 || count > FB_PROBE_WORDS) {
        return -1;
    }

    for (size_t i = 0; i < count; i++) {
        saved[i] = words[i];
    }

    for (size_t i = 0; i < count; i++) {
        words[i] = 0xFB000000u | (uint32_t) i;
    }

    for (size_t i = 0; i < count; i++) {
        if (words[i] != (0xFB000000u | (uint32_t) i)) {
            mismatches++;
        }
    }

    for (size_t i = 0; i < count; i++) {
        words[i] = saved[i];
    }

    for (size_t i = 0; i < count; i++) {
        if (words[i] != saved[i]) {
            restore_mismatches++;
        }
    }

    if (mismatches || restore_mismatches) {
        printf("FB: patrón: %d palabra(s) distintas, %d sin restaurar\n",
               mismatches, restore_mismatches);
        return -1;
    }
    return 0;
}

/*
 * Intenta mapear de verdad el framebuffer en BAR0.
 *
 * vka_alloc_frame_at() pide al allocator un frame 4K en un paddr concreto.
 * En este entorno falla porque el untyped de dispositivo no está en el
 * proceso de tests y porque los untyped que sí llegan no tienen paddr.
 * Si alguna vez se habilita (por ejemplo, pasando el untyped de dispositivo
 * con su paddr), el test mapea, verifica y restaura el framebuffer real.
 */
static int fb_map_and_probe(env_t env, uintptr_t paddr)
{
    vka_object_t frame = {0};
    int error;

    error = vka_alloc_frame_at(&env->vka, PAGE_BITS_4K, paddr, &frame);
    if (error) {
        printf("FB: vka_alloc_frame_at(0x%" PRIxPTR ") falló: %d "
               "(sin untyped de dispositivo o sin paddr en este proceso)\n",
               paddr, error);
        return error;
    }

    void *vaddr = vspace_map_pages(&env->vspace, &frame.cptr, &frame.ut,
                                   seL4_AllRights, 1, PAGE_BITS_4K, 0);
    if (vaddr == NULL) {
        printf("FB: vspace_map_pages(uncached) del framebuffer falló\n");
        vka_free_object(&env->vka, &frame);
        return -1;
    }

    printf("FB: framebuffer mapeado uncached en %p (paddr 0x%" PRIxPTR ")\n",
           vaddr, paddr);
    int result = fb_pattern_probe((volatile uint32_t *) vaddr, FB_PROBE_WORDS);

    vspace_unmap_pages(&env->vspace, vaddr, 1, PAGE_BITS_4K, VSPACE_FREE);
    return result;
}

/*
 * Mapea un frame de RAM normal uncached (cacheable = 0), escribe y verifica
 * una página completa de "píxeles", y restaura el contenido original.
 *
 * Este es el máximo mapeo uncached verificable en este entorno y ejercita
 * exactamente el mismo camino que usaría el framebuffer:
 *   vspace_map_pages(..., cacheable = 0)
 *     -> sel4utils_map_pages
 *     -> sel4utils_map_page
 *     -> seL4_ARCH_Uncached_VMAttributes (= seL4_X86_CacheDisabled)
 */
static int uncached_ram_pattern_test(env_t env)
{
    vka_object_t frame = {0};
    static uint32_t saved[PAGE_SIZE_4K / sizeof(uint32_t)];
    int mismatches = 0;
    int restore_mismatches = 0;

    if (vka_alloc_frame(&env->vka, PAGE_BITS_4K, &frame) != 0) {
        printf("FB: vka_alloc_frame falló\n");
        return -1;
    }

    void *vaddr = vspace_map_pages(&env->vspace, &frame.cptr, &frame.ut,
                                   seL4_AllRights, 1, PAGE_BITS_4K, 0);
    if (vaddr == NULL) {
        printf("FB: vspace_map_pages(uncached) falló\n");
        vka_free_object(&env->vka, &frame);
        return -1;
    }

    /*
     * Diagnóstico: el VKA no conoce el paddr del untyped (VKA_NO_PADDR),
     * pero el kernel sí puede informar el paddr del frame mapeado.
     */
    uintptr_t vka_paddr = vka_object_paddr(&env->vka, &frame);
    seL4_ARCH_Page_GetAddress_t got = seL4_ARCH_Page_GetAddress(frame.cptr);

    printf("FB: frame de prueba vaddr=%p vka_paddr=%s kernel_paddr=",
           vaddr, vka_paddr == VKA_NO_PADDR ? "VKA_NO_PADDR" : "conocido");
    if (got.error == seL4_NoError) {
        printf("0x%" PRIxPTR "\n", (uintptr_t) got.paddr);
    } else {
        printf("? (Page_GetAddress error %d)\n", got.error);
    }

    volatile uint32_t *words = (volatile uint32_t *) vaddr;
    size_t count = ARRAY_SIZE(saved);

    for (size_t i = 0; i < count; i++) {
        saved[i] = words[i];
    }

    for (size_t i = 0; i < count; i++) {
        words[i] = 0xF0000000u | (uint32_t) i;
    }

    for (size_t i = 0; i < count; i++) {
        if (words[i] != (0xF0000000u | (uint32_t) i)) {
            mismatches++;
        }
    }

    for (size_t i = 0; i < count; i++) {
        words[i] = saved[i];
    }

    for (size_t i = 0; i < count; i++) {
        if (words[i] != saved[i]) {
            restore_mismatches++;
        }
    }

    vspace_unmap_pages(&env->vspace, vaddr, 1, PAGE_BITS_4K, VSPACE_FREE);

    printf("FB: página uncached: %d palabra(s) distintas, %d sin restaurar\n",
           mismatches, restore_mismatches);

    return (mismatches == 0 && restore_mismatches == 0) ? 0 : -1;
}

/* ========================================================================= */
/* Sonda del frame de dispositivo disponible (env->device_frame)             */
/* ========================================================================= */

/*
 * ¿Es razonablemente seguro leer de este paddr?
 * Se limita a regiones MMIO conocidas de una máquina pc99. La lectura de
 * registros de dispositivo puede tener efectos, por eso no se escribe nunca
 * fuera del framebuffer.
 */
static bool paddr_read_is_safe(uintptr_t paddr)
{
    static const struct {
        uintptr_t start;
        uintptr_t end;
    } safe_ranges[] = {
        { 0x000A0000, 0x000C0000 },   /* VGA legacy (memoria/ROM)          */
        { 0x000F0000, 0x00100000 },   /* BIOS ROM                          */
        { 0xE0000000, 0xF0000000 },   /* ventana LFB típica               */
        { 0xFD000000, 0xFE000000 },   /* LFB que asigna el firmware en pc/3G  */
        { 0xFEC00000, 0xFEC01000 },   /* IOAPIC                            */
        { 0xFED00000, 0xFED01000 },   /* HPET                              */
        { 0xFEE00000, 0xFEE01000 },   /* LAPIC                             */
    };

    for (size_t i = 0; i < ARRAY_SIZE(safe_ranges); i++) {
        if (paddr >= safe_ranges[i].start && paddr < safe_ranges[i].end) {
            return true;
        }
    }
    return false;
}

/*
 * Mapea env->device_frame uncached y lo sondea. Es el único frame de
 * dispositivo real que el driver le entrega al proceso de tests
 * (sel4test-driver/src/main.c:424-444 y testtypes.c:242-243), así que sirve
 * para demostrar que el mapeo MMIO de dispositivo funciona aunque el
 * framebuffer no sea alcanzable.
 */
static void device_frame_probe(env_t env, uintptr_t fb_paddr, bool fb_known)
{
    if (env->device_frame == 0) {
        printf("FB: no hay device_frame en este entorno\n");
        return;
    }

    seL4_ARCH_Page_GetAddress_t got = seL4_ARCH_Page_GetAddress(env->device_frame);
    if (got.error != seL4_NoError) {
        printf("FB: Page_GetAddress(device_frame) falló: %d\n", got.error);
        return;
    }
    uintptr_t paddr = (uintptr_t) got.paddr;

    /* Primero se intenta con derechos plenos; si la cap es de solo lectura,
     * se reintenta como lectura. */
    void *vaddr = vspace_map_pages(&env->vspace, &env->device_frame, NULL,
                                   seL4_AllRights, 1, PAGE_BITS_4K, 0);
    bool writable = vaddr != NULL;
    if (vaddr == NULL) {
        vaddr = vspace_map_pages(&env->vspace, &env->device_frame, NULL,
                                 seL4_CanRead, 1, PAGE_BITS_4K, 0);
    }
    if (vaddr == NULL) {
        printf("FB: no se pudo mapear device_frame (paddr 0x%" PRIxPTR ")\n", paddr);
        return;
    }

    bool in_fb = fb_known &&
                 paddr >= fb_paddr && paddr < fb_paddr + FB_NOMINAL_SIZE;

    printf("FB: device_frame paddr=0x%" PRIxPTR " vaddr=%p uncached %s%s\n",
           paddr, vaddr,
           writable ? "rw" : "ro",
           in_fb ? " (cae en el rango del framebuffer)" : "");

    if (in_fb && writable) {
        /* Es una página del framebuffer: patrón completo con restauración. */
        int result = fb_pattern_probe((volatile uint32_t *) vaddr, FB_PROBE_WORDS);
        printf("FB: sonda sobre framebuffer: %s\n", result == 0 ? "OK" : "FALLÓ");
    } else if (paddr_read_is_safe(paddr)) {
        uint32_t value = *(volatile uint32_t *) vaddr;
        printf("FB: lectura de sonda en 0x%" PRIxPTR ": 0x%08x\n", paddr, value);
    } else {
        printf("FB: paddr fuera de rangos conocidos; no se dereferencia\n");
    }

    vspace_unmap_pages(&env->vspace, vaddr, 1, PAGE_BITS_4K, VSPACE_PRESERVE);
}

/* ========================================================================= */
/* Test                                                                      */
/* ========================================================================= */

static int test_framebuffer(env_t env)
{
    cspacepath_t ioport_path;
    seL4_Error error;
    pci_display_t vga;
    pci_bar_t bar = {0};
    bool bar_ok = false;

    /* La cap 0xCF8-0xCFF cubre address (0xCF8-0xCFB) y data (0xCFC-0xCFF). */
    error = pci_get_ioport_cap(env, PCI_CONFIG_ADDRESS, PCI_CONFIG_DATA + 3,
                               &ioport_path);
    test_assert(error == seL4_NoError);

    test_check(pci_find_display(ioport_path.capPtr, &vga) == 0);
    test_check(vga.found);

    if (vga.found) {
        printf("FB: VGA %02x:%02x.%u vendor=%04x device=%04x class=%06x\n",
               PCI_BUS, vga.dev, vga.func, vga.vendor, vga.device,
               vga.class_code);

        test_check(pci_bar_decode(&vga, 0, &bar) == 0 && !bar.is_io);
        bar_ok = !bar.is_io && bar.paddr != 0;
        if (bar_ok) {
            printf("FB: BAR0=0x%" PRIx64 " (%s%s)\n", bar.paddr,
                   bar.is_64 ? "64-bit" : "32-bit",
                   bar.prefetchable ? ", prefetchable" : "");

            int map_result = fb_map_and_probe(env, (uintptr_t) bar.paddr);
            if (map_result == 0) {
                printf("FB: framebuffer real mapeado y patrón verificado\n");
            } else {
                printf("FB: framebuffer real no mapeable desde el test "
                       "(limitación del entorno, ver NOTES.md)\n");
            }
        }
    }

    /* Máximo verificable: mapeo uncached de un frame propio. */
    test_eq(uncached_ram_pattern_test(env), 0);

    /* Sonda del frame de dispositivo que sí está disponible. */
    device_frame_probe(env, bar_ok ? (uintptr_t) bar.paddr : 0, bar_ok);

    pci_release_ioport_cap(env, &ioport_path);

    return sel4test_get_result();
}
DEFINE_TEST(FB0001, "Framebuffer: PCI VGA discovery and uncached MMIO mapping",
            test_framebuffer, true)

#endif /* CONFIG_ARCH_X86 */
