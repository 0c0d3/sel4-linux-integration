/*
 * Enumeración de PCI en userspace usando capacidades de I/O port.
 *
 * Mecanismo: se obtiene una cap de seL4_X86_IOPort para los puertos de
 * configuración PCI (0xCF8/0xCFC) a través del framework de sel4test
 * (env->simple / env->rpc_client), y se usa el mecanismo #1 de config
 * space (CONFIG_ADDRESS/CONFIG_DATA) con seL4_X86_IOPort_Out32/In32.
 *
 * Portado a /tmp/opencode/sel4/agents/pci/pci_test.c; pensado para vivir en
 * projects/sel4test/apps/sel4test-tests/src/tests/.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <autoconf.h>
#include <stdio.h>
#include <sel4/sel4.h>
#include <vka/vka.h>
#include <vka/capops.h>
#include <simple/simple.h>
#include <sel4rpc/client.h>
#include <rpc.pb.h>

#include "../helpers.h"

#ifdef CONFIG_ARCH_X86

/* Puerto de dirección y de datos del mecanismo #1 de configuración PCI. */
#define PCI_CONFIG_ADDRESS 0xCF8
#define PCI_CONFIG_DATA    0xCFC

/* Bit 31: habilitar la generación de configuración. */
#define PCI_CONFIG_ENABLE 0x80000000u

/* Valor que devuelve el bus para una función inexistente. */
#define PCI_VENDOR_NONE 0xFFFFu

/* Solo se enumera el bus 0, como pide el test. */
#define PCI_BUS 0

/* Offsets del header estándar (tipo 0). */
#define PCI_HEADER_VENDOR_DEVICE 0x00
#define PCI_HEADER_CLASS_REV    0x08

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
 * En este árbol get_IOPort_cap() solo autoriza el rango de COM1, así que
 * para 0xCF8-0xCFF devuelve seL4_RangeError. Como el driver sí tiene la cap
 * de IOPortControl, se cae al mismo RPC protobuf que usa arch.c, pero con
 * el rango que realmente necesita PCI. Cuando arch.c se generalice, el
 * fallback deja de usarse.
 */
static seL4_Error pci_get_ioport_cap(env_t env, uint16_t start, uint16_t end,
                                    cspacepath_t *path)
{
    seL4_Error error;

    error = vka_cspace_alloc_path(&env->vka, path);
    if (error != seL4_NoError) {
        printf("PCI: no hay slot de CSpace para la cap de I/O port: %d\n", error);
        return error;
    }

    error = simple_get_IOPort_cap(&env->simple, start, end,
                                  path->root, path->capPtr, path->capDepth);
    if (error == seL4_NoError) {
        return seL4_NoError;
    }

    if (error != seL4_RangeError) {
        printf("PCI: simple_get_IOPort_cap(0x%x-0x%x) falló: %d\n",
               start, end, error);
        pci_release_ioport_cap(env, path);
        return error;
    }

    printf("PCI: el framework rechazó 0x%x-0x%x (solo COM1); "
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
        printf("PCI: sel4rpc_call(ioport) falló\n");
        pci_release_ioport_cap(env, path);
        return seL4_InvalidArgument;
    }

    if (rpcMsg.msg.ret.errorCode != seL4_NoError) {
        printf("PCI: el driver no pudo emitir la cap 0x%x-0x%x: %d\n",
               start, end, rpcMsg.msg.ret.errorCode);
        pci_release_ioport_cap(env, path);
        return (seL4_Error)rpcMsg.msg.ret.errorCode;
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
                       ((uint32_t)bus << 16) |
                       ((uint32_t)dev << 11) |
                       ((uint32_t)func << 8) |
                       (offset & 0xFC);
    seL4_Error error;

    error = seL4_X86_IOPort_Out32(ioport, PCI_CONFIG_ADDRESS, address);
    if (error != seL4_NoError) {
        printf("PCI: Out32(0x%x, 0x%08x) falló: %d\n",
               PCI_CONFIG_ADDRESS, address, error);
        return -1;
    }

    seL4_X86_IOPort_In32_t in = seL4_X86_IOPort_In32(ioport, PCI_CONFIG_DATA);
    if (in.error != seL4_NoError) {
        printf("PCI: In32(0x%x) falló: %d\n", PCI_CONFIG_DATA, in.error);
        return -1;
    }

    *value = in.result;
    return 0;
}

static int test_pci_enumeration(env_t env)
{
    cspacepath_t ioport_path;
    seL4_Error error;
    int devices = 0;
    int invalid_vendor = 0;
    int host_bridge = 0;
    int vga = 0;
    int ide = 0;

    /* Una sola cap 0xCF8-0xCFF cubre address (0xCF8-0xCFB) y data (0xCFC-0xCFF). */
    error = pci_get_ioport_cap(env, PCI_CONFIG_ADDRESS, PCI_CONFIG_DATA + 3,
                               &ioport_path);
    test_assert(error == seL4_NoError);

    printf("PCI: enumerando bus %d (config 0x%x/0x%x)\n",
           PCI_BUS, PCI_CONFIG_ADDRESS, PCI_CONFIG_DATA);

    for (int dev = 0; dev < 32; dev++) {
        for (int func = 0; func < 8; func++) {
            uint32_t id;
            int err;

            err = pci_read_config32(ioport_path.capPtr, PCI_BUS, dev, func,
                                    PCI_HEADER_VENDOR_DEVICE, &id);
            test_check(err == 0);
            if (err) {
                continue;
            }

            uint16_t vendor = id & 0xFFFF;
            uint16_t device = id >> 16;

            if (vendor == PCI_VENDOR_NONE) {
                continue;
            }

            uint32_t class_rev;
            err = pci_read_config32(ioport_path.capPtr, PCI_BUS, dev, func,
                                    PCI_HEADER_CLASS_REV, &class_rev);
            test_check(err == 0);
            if (err) {
                continue;
            }

            /* class_rev = rev[7:0] | prog-if[15:8] | subclass[23:16] | class[31:24] */
            uint32_t class_code = class_rev >> 8;

            printf("PCI: %02x:%02x.%u vendor=%04x device=%04x class=%06x\n",
                   PCI_BUS, dev, func, vendor, device, class_code);

            devices++;
            if (vendor == 0x0000) {
                invalid_vendor++;
            }

            switch (class_code >> 16) {
            case 0x01: /* mass storage (IDE/SATA) */
                ide++;
                break;
            case 0x03: /* display (VGA) */
                vga++;
                break;
            case 0x06: /* bridge (host bridge, PCI-PCI, ...) */
                host_bridge++;
                break;
            default:
                break;
            }
        }
    }

    printf("PCI: resumen: %d dispositivo(s), host_bridge=%d vga=%d ide=%d, "
           "vendor inválido=%d\n", devices, host_bridge, vga, ide, invalid_vendor);

    test_check(devices > 0);
    test_check(invalid_vendor == 0);
    /* En QEMU pc99 al menos aparece el puente host (i440FX/q35) o VGA/IDE. */
    test_check(host_bridge > 0 || vga > 0 || ide > 0);

    pci_release_ioport_cap(env, &ioport_path);

    return sel4test_get_result();
}

DEFINE_TEST(PCICONF0001, "PCI: enumerate bus 0 config space through IOPort caps",
            test_pci_enumeration, true)

#endif /* CONFIG_ARCH_X86 */
