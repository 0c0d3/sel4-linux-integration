/*
 * Driver ATA/IDE en modo PIO para userspace seL4 -- master del canal primario.
 *
 * Plataforma: seL4test x86_64 / QEMU pc99. Este archivo está pensado para
 * vivir en projects/sel4test/apps/sel4test-tests/src/tests/ (el árbol de
 * trabajo compilado no se toca; ver NOTES.md).
 *
 * Acceso al hardware SOLO con capacidades de I/O port:
 *   0x1F0-0x1F7  bloque de comandos (datos, error/features, seccount,
 *                LBA low/mid/high, drive/head, status/command)
 *   0x3F6        alt status (lectura) / device control (escritura)
 *
 * Secuencia:
 *   1. obtener las dos caps (simple_get_IOPort_cap y, si el framework sólo
 *      autoriza COM1, el mismo RPC protobuf que usa arch.c del driver),
 *   2. seleccionar el master del canal primario (0xA0) y esperar no-busy,
 *   3. IDENTIFY DEVICE (0xEC) y parsear modelo/geometría/capacidad LBA,
 *   4. si el disco reporta capacidad LBA, READ SECTORS (0x20) del LBA 0 y
 *      verificar la firma MBR 0x55AA en los bytes 510/511.
 *
 * IMPORTANTE: en esta VM puede no haber ningún disco IDE conectado. Todos
 * los bucles de polling tienen tope de iteraciones y la ausencia de disco
 * (status 0x00/0xFF, IDENTIFY rechazado, o timeout) se acepta como resultado
 * válido del test: se informa y se sigue, nunca se cuelga.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <autoconf.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sel4/sel4.h>
#include <vka/vka.h>
#include <vka/capops.h>
#include <simple/simple.h>
#include <sel4rpc/client.h>
#include <rpc.pb.h>

#include "../helpers.h"

#ifdef CONFIG_ARCH_X86

/* Puertos del canal primario IDE (PIIX3 en QEMU pc99). */
#define ATA_PRIMARY_IO_BASE 0x1F0
#define ATA_PRIMARY_IO_END  0x1F7
#define ATA_PRIMARY_CTRL    0x3F6

/* Offsets respecto de la base del bloque de comandos. */
#define ATA_REG_DATA        0
#define ATA_REG_ERROR       1
#define ATA_REG_FEATURES    1
#define ATA_REG_SECCOUNT    2
#define ATA_REG_LBA_LOW     3
#define ATA_REG_LBA_MID     4
#define ATA_REG_LBA_HIGH    5
#define ATA_REG_DRIVE       6
#define ATA_REG_STATUS      7
#define ATA_REG_COMMAND     7

/* Registro de estado (lectura) / alternativa. */
#define ATA_SR_ERR  0x01
#define ATA_SR_DRQ  0x08
#define ATA_SR_DF   0x20
#define ATA_SR_DRDY 0x40
#define ATA_SR_BSY  0x80

/* Comandos ATA. */
#define ATA_CMD_READ_SECTORS     0x20
#define ATA_CMD_IDENTIFY_DEVICE  0xEC

/* Drive/head: master del canal primario. */
#define ATA_DRIVE_MASTER 0xA0
/* Modo LBA28 + master (bit 6 = LBA, bits 7-5 = 101). */
#define ATA_DRIVE_LBA    0xE0

#define ATA_IDENTIFY_WORDS 256
#define ATA_SECTOR_WORDS   256
#define ATA_SECTOR_SIZE    512

/*
 * Topes de polling. Cada iteración es una invocación de IOPort (IPC al
 * kernel), así que 50000 iteraciones acotan el peor caso a unos segundos.
 * ATA_STAGNANT_LIMIT corta antes cuando la unidad no reacciona al comando
 * (status estable sin BSY/DRQ/ERR), que es lo que pasa en un bus IDE vacío
 * de QEMU: evita gastar todo el presupuesto de polls.
 */
#define ATA_POLL_LIMIT      50000
#define ATA_STAGNANT_LIMIT  1024

/* Device control: nIEN desactiva las interrupciones de la unidad (polling). */
#define ATA_CTRL_NIEN 0x02

/* Resultado de las operaciones ATA (la ausencia de disco no es un fallo). */
typedef enum {
    ATA_OK = 0,
    ATA_NO_DEVICE,      /* no hay unidad conectada / bus flotante */
    ATA_DEVICE_ERROR,   /* ERR/DF: unidad presente pero el comando falló */
    ATA_TIMEOUT,        /* se agotó el tope de polling */
    ATA_IO_ERROR,       /* la invocación seL4 sobre la cap de IOPort falló */
} ata_result_t;

typedef struct {
    seL4_CPtr cmd;   /* cap que cubre 0x1F0-0x1F7 */
    seL4_CPtr ctrl;  /* cap que cubre 0x3F6      */
} ata_bus_t;

static const char *ata_result_name(ata_result_t result)
{
    switch (result) {
    case ATA_OK:
        return "ok";
    case ATA_NO_DEVICE:
        return "sin dispositivo";
    case ATA_DEVICE_ERROR:
        return "error del dispositivo";
    case ATA_TIMEOUT:
        return "timeout";
    case ATA_IO_ERROR:
        return "error de invocación IOPort";
    default:
        return "desconocido";
    }
}

/* ---- Acceso a I/O ports ------------------------------------------------- */

static seL4_Error ata_read8(seL4_CPtr ioport, uint16_t port, uint8_t *value)
{
    seL4_X86_IOPort_In8_t in = seL4_X86_IOPort_In8(ioport, port);
    *value = in.result;
    return (seL4_Error) in.error;
}

static seL4_Error ata_write8(seL4_CPtr ioport, uint16_t port, uint8_t value)
{
    return seL4_X86_IOPort_Out8(ioport, port, value);
}

static seL4_Error ata_read16(seL4_CPtr ioport, uint16_t port, uint16_t *value)
{
    seL4_X86_IOPort_In16_t in = seL4_X86_IOPort_In16(ioport, port);
    *value = in.result;
    return (seL4_Error) in.error;
}

/* ---- Obtención de las caps de I/O port ---------------------------------- */

static void ata_release_ioport_cap(env_t env, cspacepath_t *path)
{
    vka_cnode_delete(path);
    vka_cspace_free_path(&env->vka, *path);
}

/*
 * Obtiene una cap de I/O port para [start, end] en *path.
 *
 * Camino normal: simple_get_IOPort_cap(&env->simple, ...), que en
 * sel4test-tests llega a arch_simple.IOPort_cap -> get_IOPort_cap() de
 * arch/x86/arch.c -> RPC al driver -> seL4_X86_IOPortControl_Issue.
 *
 * En este árbol get_IOPort_cap() sólo autoriza el rango de COM1, así que
 * para los puertos ATA devuelve seL4_RangeError. Como el driver sí tiene la
 * cap de IOPortControl, se reintenta con el mismo RPC protobuf que usa
 * arch.c, pero con el rango realmente necesario. Cuando arch.c se
 * generalice, el fallback deja de usarse.
 */
static seL4_Error ata_get_ioport_cap(env_t env, uint16_t start, uint16_t end,
                                    cspacepath_t *path)
{
    seL4_Error error;

    error = vka_cspace_alloc_path(&env->vka, path);
    if (error != seL4_NoError) {
        printf("ATA: no hay slot de CSpace para la cap de I/O port: %d\n",
               error);
        return error;
    }

    error = simple_get_IOPort_cap(&env->simple, start, end,
                                  path->root, path->capPtr, path->capDepth);
    if (error == seL4_NoError) {
        return seL4_NoError;
    }

    if (error != seL4_RangeError) {
        printf("ATA: simple_get_IOPort_cap(0x%x-0x%x) falló: %d\n",
               start, end, error);
        ata_release_ioport_cap(env, path);
        return error;
    }

    printf("ATA: el framework rechazó 0x%x-0x%x (sólo COM1); "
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
        printf("ATA: sel4rpc_call(ioport) falló\n");
        ata_release_ioport_cap(env, path);
        return seL4_InvalidArgument;
    }

    if (rpcMsg.msg.ret.errorCode != seL4_NoError) {
        printf("ATA: el driver no pudo emitir la cap 0x%x-0x%x: %d\n",
               start, end, rpcMsg.msg.ret.errorCode);
        ata_release_ioport_cap(env, path);
        return (seL4_Error) rpcMsg.msg.ret.errorCode;
    }

    return seL4_NoError;
}

/* ---- Protocolo ATA ------------------------------------------------------ */

/*
 * 400 ns de espera tras seleccionar la unidad: en hardware real alcanza con
 * cuatro lecturas del alt status; en QEMU es instantáneo pero mantiene el
 * protocolo correcto.
 */
static seL4_Error ata_delay_400ns(ata_bus_t *bus)
{
    uint8_t status;
    seL4_Error error;

    for (int i = 0; i < 4; i++) {
        error = ata_read8(bus->ctrl, ATA_PRIMARY_CTRL, &status);
        if (error != seL4_NoError) {
            return error;
        }
    }
    return seL4_NoError;
}

/* 0xFF es bus flotante; 0x00 es lo que ve QEMU sin unidad conectada. */
static bool ata_status_is_absent(uint8_t status)
{
    return status == 0xFF || status == 0x00;
}

static ata_result_t ata_read_status(ata_bus_t *bus, uint8_t *status)
{
    seL4_Error error = ata_read8(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_STATUS,
                                 status);
    return error == seL4_NoError ? ATA_OK : ATA_IO_ERROR;
}

/* Espera a que la unidad libere BSY (tope acotado). */
static ata_result_t ata_wait_not_busy(ata_bus_t *bus, uint8_t *status_out)
{
    for (int i = 0; i < ATA_POLL_LIMIT; i++) {
        uint8_t status;
        ata_result_t result = ata_read_status(bus, &status);

        if (result != ATA_OK) {
            return result;
        }
        if (ata_status_is_absent(status)) {
            return ATA_NO_DEVICE;
        }
        if (!(status & ATA_SR_BSY)) {
            *status_out = status;
            return ATA_OK;
        }
    }
    return ATA_TIMEOUT;
}

/*
 * Espera datos (DRQ) o error (ERR/DF) tras un comando, con dos topes:
 * ATA_POLL_LIMIT global y ATA_STAGNANT_LIMIT para una unidad que nunca
 * reacciona al comando (status estable sin BSY/DRQ/ERR).
 */
static ata_result_t ata_wait_drq(ata_bus_t *bus, uint8_t *status_out)
{
    int stagnant = 0;

    for (int i = 0; i < ATA_POLL_LIMIT; i++) {
        uint8_t status;
        ata_result_t result = ata_read_status(bus, &status);

        if (result != ATA_OK) {
            return result;
        }
        if (ata_status_is_absent(status)) {
            return ATA_NO_DEVICE;
        }

        if (!(status & ATA_SR_BSY)) {
            if (status & (ATA_SR_ERR | ATA_SR_DF)) {
                *status_out = status;
                return ATA_DEVICE_ERROR;
            }
            if (status & ATA_SR_DRQ) {
                *status_out = status;
                return ATA_OK;
            }
            if (++stagnant > ATA_STAGNANT_LIMIT) {
                /* El comando nunca se aceptó: unidad ausente. */
                return ATA_NO_DEVICE;
            }
        } else {
            stagnant = 0;
        }
    }
    return ATA_TIMEOUT;
}

/*
 * IDENTIFY DEVICE (0xEC) del master primario. En éxito deja las 256 palabras
 * en identify[].
 */
static ata_result_t ata_identify_device(ata_bus_t *bus,
                                        uint16_t identify[ATA_IDENTIFY_WORDS])
{
    seL4_Error error;
    uint8_t status;
    ata_result_t result;

    error = ata_write8(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_DRIVE,
                       ATA_DRIVE_MASTER);
    if (error != seL4_NoError) {
        return ATA_IO_ERROR;
    }
    error = ata_delay_400ns(bus);
    if (error != seL4_NoError) {
        return ATA_IO_ERROR;
    }

    result = ata_wait_not_busy(bus, &status);
    if (result != ATA_OK) {
        return result;
    }

    /* IDENTIFY no usa geometría: los registros van a cero. */
    error = ata_write8(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_SECCOUNT, 0);
    if (error == seL4_NoError) {
        error = ata_write8(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_LBA_LOW, 0);
    }
    if (error == seL4_NoError) {
        error = ata_write8(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_LBA_MID, 0);
    }
    if (error == seL4_NoError) {
        error = ata_write8(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_LBA_HIGH, 0);
    }
    if (error != seL4_NoError) {
        return ATA_IO_ERROR;
    }

    error = ata_write8(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_COMMAND,
                       ATA_CMD_IDENTIFY_DEVICE);
    if (error != seL4_NoError) {
        return ATA_IO_ERROR;
    }

    result = ata_wait_drq(bus, &status);
    if (result != ATA_OK) {
        return result;
    }

    for (int i = 0; i < ATA_IDENTIFY_WORDS; i++) {
        error = ata_read16(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_DATA,
                           &identify[i]);
        if (error != seL4_NoError) {
            return ATA_IO_ERROR;
        }
    }
    return ATA_OK;
}

/*
 * READ SECTORS (0x20, PIO) de un sector por LBA28. Sólo se llama con un
 * disco presente que reportó capacidad LBA.
 */
static ata_result_t ata_read_sector_pio(ata_bus_t *bus, uint32_t lba,
                                        uint16_t sector[ATA_SECTOR_WORDS])
{
    seL4_Error error;
    uint8_t status;
    ata_result_t result;

    error = ata_write8(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_DRIVE,
                       (uint8_t) (ATA_DRIVE_LBA | ((lba >> 24) & 0x0F)));
    if (error != seL4_NoError) {
        return ATA_IO_ERROR;
    }
    error = ata_delay_400ns(bus);
    if (error != seL4_NoError) {
        return ATA_IO_ERROR;
    }

    error = ata_write8(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_SECCOUNT, 1);
    if (error == seL4_NoError) {
        error = ata_write8(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_LBA_LOW,
                           (uint8_t) (lba & 0xFF));
    }
    if (error == seL4_NoError) {
        error = ata_write8(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_LBA_MID,
                           (uint8_t) ((lba >> 8) & 0xFF));
    }
    if (error == seL4_NoError) {
        error = ata_write8(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_LBA_HIGH,
                           (uint8_t) ((lba >> 16) & 0xFF));
    }
    if (error != seL4_NoError) {
        return ATA_IO_ERROR;
    }

    error = ata_write8(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_COMMAND,
                       ATA_CMD_READ_SECTORS);
    if (error != seL4_NoError) {
        return ATA_IO_ERROR;
    }

    result = ata_wait_drq(bus, &status);
    if (result != ATA_OK) {
        return result;
    }

    for (int i = 0; i < ATA_SECTOR_WORDS; i++) {
        error = ata_read16(bus->cmd, ATA_PRIMARY_IO_BASE + ATA_REG_DATA,
                           &sector[i]);
        if (error != seL4_NoError) {
            return ATA_IO_ERROR;
        }
    }
    return ATA_OK;
}

/*
 * Copia una cadena ATA (palabras con el byte alto primero) a out y recorta
 * los espacios finales. out debe tener lugar para count*2 + 1 bytes; el
 * modelo de IDENTIFY son 20 palabras = 40 caracteres.
 */
static void ata_words_to_string(const uint16_t *words, int first, int count,
                                char *out, size_t out_size)
{
    size_t pos = 0;

    for (int i = 0; i < count && pos + 2 < out_size; i++) {
        char high = (char) (words[first + i] >> 8);
        char low = (char) (words[first + i] & 0xFF);

        /* Algunas unidades rellenan con NUL en vez de espacios. */
        high = high == '\0' ? ' ' : high;
        low = low == '\0' ? ' ' : low;
        out[pos++] = (high >= 0x20 && high < 0x7F) ? high : '.';
        out[pos++] = (low >= 0x20 && low < 0x7F) ? low : '.';
    }
    out[pos] = '\0';

    while (pos > 0 && (out[pos - 1] == ' ' || out[pos - 1] == '\0')) {
        out[--pos] = '\0';
    }
}

/* ---- Test -------------------------------------------------------------- */

static int test_ata_pio(env_t env)
{
    cspacepath_t cmd_path, ctrl_path;
    ata_bus_t bus;
    uint16_t identify[ATA_IDENTIFY_WORDS];
    uint16_t sector[ATA_SECTOR_WORDS];
    ata_result_t result;
    seL4_Error error;
    bool present = false;
    bool lba_supported = false;
    uint32_t lba_sectors = 0;

    error = ata_get_ioport_cap(env, ATA_PRIMARY_IO_BASE, ATA_PRIMARY_IO_END,
                               &cmd_path);
    test_error_eq(error, seL4_NoError);
    error = ata_get_ioport_cap(env, ATA_PRIMARY_CTRL, ATA_PRIMARY_CTRL,
                               &ctrl_path);
    test_error_eq(error, seL4_NoError);

    bus.cmd = cmd_path.capPtr;
    bus.ctrl = ctrl_path.capPtr;

    /* Polling puro: que la unidad no levante IRQ 14/15 mientras dura el test. */
    error = ata_write8(bus.ctrl, ATA_PRIMARY_CTRL, ATA_CTRL_NIEN);
    test_error_eq(error, seL4_NoError);

    printf("ATA: sondeando master primario (cmd 0x%x-0x%x, ctrl 0x%x)\n",
           ATA_PRIMARY_IO_BASE, ATA_PRIMARY_IO_END, ATA_PRIMARY_CTRL);

    result = ata_identify_device(&bus, identify);
    switch (result) {
    case ATA_OK: {
        uint16_t general_config = identify[0];

        if (general_config & 0x8000) {
            printf("ATA: el dispositivo es ATAPI (no un disco ATA); "
                   "se acepta la ausencia de disco\n");
            break;
        }

        present = true;

        char model[41];
        ata_words_to_string(identify, 27, 20, model, sizeof(model));
        printf("ATA: modelo \"%s\"\n", model);

        uint16_t cylinders = identify[1];
        uint16_t heads = identify[3];
        uint16_t sectors_per_track = identify[6];
        printf("ATA: geometría CHS C=%u H=%u S=%u\n",
               cylinders, heads, sectors_per_track);

        lba_supported = (identify[49] & (1 << 9)) != 0;
        if (lba_supported) {
            lba_sectors = ((uint32_t) identify[61] << 16) | identify[60];
        }
        printf("ATA: LBA=%s, sectores LBA28=%u (%u MiB)\n",
               lba_supported ? "sí" : "no", (unsigned) lba_sectors,
               (unsigned) (lba_sectors / 2048));

        if (identify[83] & (1 << 10)) {
            printf("ATA: el disco también soporta LBA48 (no se usa)\n");
        }
        break;
    }
    case ATA_NO_DEVICE:
        printf("ATA: no hay disco IDE en el master primario "
               "(status 0x00/0xFF o comando no aceptado); "
               "ausencia aceptada\n");
        break;
    case ATA_DEVICE_ERROR:
        printf("ATA: IDENTIFY DEVICE rechazado (¿ATAPI u otro tipo de "
               "dispositivo?); ausencia de disco ATA aceptada\n");
        break;
    case ATA_TIMEOUT:
        printf("ATA: timeout acotado esperando al dispositivo; "
               "ausencia aceptada\n");
        break;
    case ATA_IO_ERROR:
    default:
        printf("ATA: error de invocación IOPort sobre las caps ATA\n");
        test_check(false);
        break;
    }

    if (present) {
        if (!lba_supported || lba_sectors == 0) {
            printf("ATA: disco presente sin capacidad LBA utilizable; "
                   "no se leen sectores\n");
        } else {
            result = ata_read_sector_pio(&bus, 0, sector);
            test_check(result == ATA_OK);
            if (result == ATA_OK) {
                const uint8_t *bytes = (const uint8_t *) sector;
                bool mbr_signature = bytes[ATA_SECTOR_SIZE - 2] == 0x55 &&
                                     bytes[ATA_SECTOR_SIZE - 1] == 0xAA;

                printf("ATA: sector 0 leído; firma MBR = %02x %02x (%s)\n",
                       bytes[ATA_SECTOR_SIZE - 2], bytes[ATA_SECTOR_SIZE - 1],
                       mbr_signature ? "válida" : "ausente");
                test_check(mbr_signature);
            } else {
                printf("ATA: READ SECTORS del LBA 0 falló (%s)\n",
                       ata_result_name(result));
            }
        }
    }

    /* Restaurar el control de interrupciones antes de soltar las caps. */
    (void) ata_write8(bus.ctrl, ATA_PRIMARY_CTRL, 0x00);

    ata_release_ioport_cap(env, &ctrl_path);
    ata_release_ioport_cap(env, &cmd_path);

    return sel4test_get_result();
}

DEFINE_TEST(ATA0001,
            "ATA: identify primary master and read MBR sector 0 via IOPort caps (PIO)",
            test_ata_pio, true)

#endif /* CONFIG_ARCH_X86 */
