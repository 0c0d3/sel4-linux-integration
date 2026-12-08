/*
 * Driver de RTC/CMOS en userspace seL4 (x86_64 / pc99).
 *
 * Mecanismo: se obtienen caps de seL4_X86_IOPort para los puertos 0x70
 * (índice CMOS) y 0x71 (datos CMOS) a través del framework de sel4test
 * (env->simple / env->rpc_client) y se leen los registros del RTC
 * MC146818A con seL4_X86_IOPort_Out8/In8.
 *
 * 0x70/0x71 no están autorizados por arch.c (que solo permite COM1), así
 * que ante seL4_RangeError se cae al RPC protobuf del driver, igual que
 * pci_personality.c.
 *
 * Pensado para vivir en
 * projects/sel4test/apps/sel4test-tests/src/tests/rtc_personality.c.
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
#include <utils/util.h>

#include "../helpers.h"

#ifdef CONFIG_ARCH_X86

/* Puertos del RTC/CMOS en el PC (MC146818A y compatibles). */
#define RTC_INDEX_PORT 0x70
#define RTC_DATA_PORT  0x71

/* Registros CMOS relevantes. */
#define RTC_REG_SECONDS 0x00
#define RTC_REG_MINUTES 0x02
#define RTC_REG_HOURS   0x04
#define RTC_REG_DAY     0x07
#define RTC_REG_MONTH   0x08
#define RTC_REG_YEAR    0x09
#define RTC_REG_A       0x0A
#define RTC_REG_B       0x0B
#define RTC_REG_CENTURY 0x32

/* Registro A: bit 7 = update in progress (UIP). */
#define RTC_A_UIP 0x80

/* Registro B: bit 2 = modo binario (0 = BCD), bit 1 = 24 h (0 = 12 h),
 * bit 7 = SET (los registros de hora están congelados). */
#define RTC_B_24H    0x02
#define RTC_B_BINARY 0x04
#define RTC_B_SET    0x80

/* Bit 7 de 0x70: enmascara la NMI mientras se accede al CMOS. */
#define RTC_NMI_DISABLE 0x80

/* La actualización del RTC dura ~2 ms; sondeo acotado para no colgarse. */
#define RTC_UIP_POLL_LIMIT 100000
/* Reintentos para obtener dos lecturas consecutivas iguales. */
#define RTC_READ_ATTEMPTS 10

typedef struct rtc_ports {
    cspacepath_t index; /* 0x70 */
    cspacepath_t data;  /* 0x71 */
} rtc_ports_t;

/*
 * Valores crudos tal como los devuelve el CMOS (posiblemente BCD).
 * Todos los campos son uint8_t: no hay padding y memcmp es seguro.
 */
typedef struct rtc_raw {
    uint8_t seconds;
    uint8_t minutes;
    uint8_t hours;
    uint8_t day;
    uint8_t month;
    uint8_t year;
    uint8_t century;
    uint8_t reg_a;
    uint8_t reg_b;
} rtc_raw_t;

/* Valores ya convertidos a decimal y a formato 24 h. */
typedef struct rtc_time {
    unsigned seconds;
    unsigned minutes;
    unsigned hours;
    unsigned day;
    unsigned month;
    unsigned year;    /* dos dígitos, como lo guarda el RTC */
    unsigned century; /* siglo usado para mostrar el año completo */
    bool bcd;         /* el chip entregó BCD */
    bool h12;         /* el chip estaba en modo 12 h */
} rtc_time_t;

/* Borra la cap (si existe) y libera el slot de CSpace. */
static void rtc_release_ioport_cap(env_t env, cspacepath_t *path)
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
 * para 0x70/0x71 devuelve seL4_RangeError. Como el driver sí tiene la cap
 * de IOPortControl, se cae al mismo RPC protobuf que usa arch.c, pero con
 * el rango que realmente necesita el RTC. Cuando arch.c se generalice, el
 * fallback deja de usarse.
 */
static seL4_Error rtc_get_ioport_cap(env_t env, uint16_t start, uint16_t end,
                                    cspacepath_t *path)
{
    seL4_Error error;

    error = vka_cspace_alloc_path(&env->vka, path);
    if (error != seL4_NoError) {
        printf("RTC: no hay slot de CSpace para la cap de I/O port: %d\n", error);
        return error;
    }

    error = simple_get_IOPort_cap(&env->simple, start, end,
                                  path->root, path->capPtr, path->capDepth);
    if (error == seL4_NoError) {
        return seL4_NoError;
    }

    if (error != seL4_RangeError) {
        printf("RTC: simple_get_IOPort_cap(0x%x-0x%x) falló: %d\n",
               start, end, error);
        rtc_release_ioport_cap(env, path);
        return error;
    }

    printf("RTC: el framework rechazó 0x%x-0x%x (solo COM1); "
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
        printf("RTC: sel4rpc_call(ioport 0x%x-0x%x) falló\n", start, end);
        rtc_release_ioport_cap(env, path);
        return seL4_InvalidArgument;
    }

    if (rpcMsg.msg.ret.errorCode != seL4_NoError) {
        printf("RTC: el driver no pudo emitir la cap 0x%x-0x%x: %d\n",
               start, end, rpcMsg.msg.ret.errorCode);
        rtc_release_ioport_cap(env, path);
        return (seL4_Error) rpcMsg.msg.ret.errorCode;
    }

    return seL4_NoError;
}

/* Pide una cap por cada puerto: 0x70 (índice) y 0x71 (datos). */
static seL4_Error rtc_ioport_init(env_t env, rtc_ports_t *rtc)
{
    seL4_Error error;

    error = rtc_get_ioport_cap(env, RTC_INDEX_PORT, RTC_INDEX_PORT,
                               &rtc->index);
    if (error != seL4_NoError) {
        return error;
    }

    error = rtc_get_ioport_cap(env, RTC_DATA_PORT, RTC_DATA_PORT,
                              &rtc->data);
    if (error != seL4_NoError) {
        rtc_release_ioport_cap(env, &rtc->index);
    }

    return error;
}

static void rtc_ioport_release(env_t env, rtc_ports_t *rtc)
{
    /* Deja el registro de control en el estado de arranque: NMI habilitada. */
    seL4_X86_IOPort_Out8(rtc->index.capPtr, RTC_INDEX_PORT, 0);

    rtc_release_ioport_cap(env, &rtc->index);
    rtc_release_ioport_cap(env, &rtc->data);
}

/*
 * Selecciona un registro CMOS y devuelve su contenido.
 * Se mantiene la NMI enmascarada (bit 7 de 0x70) durante el acceso.
 */
static seL4_Error cmos_read(rtc_ports_t *rtc, uint8_t reg, uint8_t *value)
{
    seL4_Error error;
    seL4_X86_IOPort_In8_t in;

    error = seL4_X86_IOPort_Out8(rtc->index.capPtr, RTC_INDEX_PORT,
                                 (seL4_Word)(RTC_NMI_DISABLE | (reg & 0x7F)));
    if (error != seL4_NoError) {
        return error;
    }

    in = seL4_X86_IOPort_In8(rtc->data.capPtr, RTC_DATA_PORT);
    if (in.error != seL4_NoError) {
        return (seL4_Error) in.error;
    }

    *value = in.result;
    return seL4_NoError;
}

/*
 * Espera a que el RTC termine la actualización en curso (UIP = 0).
 * El sondeo es acotado; si se agota se devuelve seL4_IllegalOperation como
 * código local de timeout (seL4_Error no tiene un valor de timeout).
 */
static seL4_Error rtc_wait_uip_clear(rtc_ports_t *rtc)
{
    for (unsigned i = 0; i < RTC_UIP_POLL_LIMIT; i++) {
        uint8_t reg_a;
        seL4_Error error = cmos_read(rtc, RTC_REG_A, &reg_a);

        if (error != seL4_NoError) {
            printf("RTC: no se pudo leer el registro A: %d\n", error);
            return error;
        }
        if ((reg_a & RTC_A_UIP) == 0) {
            return seL4_NoError;
        }
    }

    printf("RTC: UIP no bajó tras %u lecturas\n", (unsigned) RTC_UIP_POLL_LIMIT);
    return seL4_IllegalOperation;
}

/* Lee una vez todos los registros que nos interesan. */
static seL4_Error rtc_read_once(rtc_ports_t *rtc, rtc_raw_t *raw)
{
    const struct {
        uint8_t reg;
        uint8_t *dest;
    } reads[] = {
        { RTC_REG_SECONDS, &raw->seconds },
        { RTC_REG_MINUTES, &raw->minutes },
        { RTC_REG_HOURS,   &raw->hours },
        { RTC_REG_DAY,     &raw->day },
        { RTC_REG_MONTH,   &raw->month },
        { RTC_REG_YEAR,    &raw->year },
        { RTC_REG_CENTURY, &raw->century },
        { RTC_REG_A,       &raw->reg_a },
        { RTC_REG_B,       &raw->reg_b },
    };

    for (size_t i = 0; i < ARRAY_SIZE(reads); i++) {
        seL4_Error error = cmos_read(rtc, reads[i].reg, reads[i].dest);

        if (error != seL4_NoError) {
            printf("RTC: lectura CMOS del registro 0x%02x falló: %d\n",
                   reads[i].reg, error);
            return error;
        }
    }

    return seL4_NoError;
}

/*
 * Espera a que no haya actualización y hace dos lecturas completas
 * consecutivas: si coinciden, el valor es consistente (no cayó justo en un
 * cambio de segundo). Se reintenta hasta RTC_READ_ATTEMPTS veces.
 */
static seL4_Error rtc_read_stable(rtc_ports_t *rtc, rtc_raw_t *raw)
{
    rtc_raw_t previous;

    for (unsigned attempt = 0; attempt < RTC_READ_ATTEMPTS; attempt++) {
        seL4_Error error;

        error = rtc_wait_uip_clear(rtc);
        if (error != seL4_NoError) {
            return error;
        }
        error = rtc_read_once(rtc, &previous);
        if (error != seL4_NoError) {
            return error;
        }

        error = rtc_wait_uip_clear(rtc);
        if (error != seL4_NoError) {
            return error;
        }
        error = rtc_read_once(rtc, raw);
        if (error != seL4_NoError) {
            return error;
        }

        if (memcmp(&previous, raw, sizeof(*raw)) == 0) {
            return seL4_NoError;
        }

        printf("RTC: lectura inestable (intento %u), reintentando\n",
               attempt + 1);
    }

    return seL4_IllegalOperation;
}

static unsigned rtc_bcd_to_bin(uint8_t value)
{
    return (unsigned) (value & 0x0F) + 10u * (unsigned) (value >> 4);
}

/*
 * Convierte los valores crudos a decimal y 24 h usando el registro B:
 *   bit 2: 1 = binario, 0 = BCD
 *   bit 1: 1 = 24 h,   0 = 12 h (bit 7 de horas = PM)
 */
static void rtc_convert(const rtc_raw_t *raw, rtc_time_t *time)
{
    bool bcd = (raw->reg_b & RTC_B_BINARY) == 0;
    bool h12 = (raw->reg_b & RTC_B_24H) == 0;
    bool pm = false;
    uint8_t hours = raw->hours;

    if (h12) {
        /* El bit PM hay que sacarlo antes de interpretar el BCD. */
        pm = (hours & 0x80) != 0;
        hours &= 0x7F;
    }

    time->bcd = bcd;
    time->h12 = h12;
    time->seconds = bcd ? rtc_bcd_to_bin(raw->seconds) : raw->seconds;
    time->minutes = bcd ? rtc_bcd_to_bin(raw->minutes) : raw->minutes;
    time->hours = bcd ? rtc_bcd_to_bin(hours) : hours;
    time->day = bcd ? rtc_bcd_to_bin(raw->day) : raw->day;
    time->month = bcd ? rtc_bcd_to_bin(raw->month) : raw->month;
    time->year = bcd ? rtc_bcd_to_bin(raw->year) : raw->year;

    if (h12) {
        if (time->hours == 12) {
            /* 12 AM es medianoche (0 h) y 12 PM es mediodía (12 h). */
            time->hours = pm ? 12 : 0;
        } else if (pm) {
            time->hours += 12;
        }
    }

    /* 0x32 es el registro de siglo habitual; si no es válido se asume 20xx. */
    unsigned century = bcd ? rtc_bcd_to_bin(raw->century) : raw->century;
    time->century = (century >= 19 && century <= 21) ? century : 20;
}

static int test_rtc_cmos(env_t env)
{
    rtc_ports_t rtc;
    rtc_raw_t raw;
    rtc_time_t time;
    seL4_Error error;

    error = rtc_ioport_init(env, &rtc);
    test_assert(error == seL4_NoError);

    error = rtc_read_stable(&rtc, &raw);
    test_check(error == seL4_NoError);

    if (error == seL4_NoError) {
        rtc_convert(&raw, &time);

        if (raw.reg_b & RTC_B_SET) {
            printf("RTC: advertencia: el bit SET del registro B está "
                   "activo; la hora puede estar congelada\n");
        }

        printf("RTC: %04u-%02u-%02u %02u:%02u:%02u "
               "(%s, %s, regA=0x%02x regB=0x%02x, reg siglo=0x%02x)\n",
               time.century * 100 + time.year, time.month, time.day,
               time.hours, time.minutes, time.seconds,
               time.bcd ? "BCD" : "binario",
               time.h12 ? "12 h" : "24 h",
               raw.reg_a, raw.reg_b, raw.century);

        test_check(time.seconds < 60);
        test_check(time.minutes < 60);
        test_check(time.hours < 24);
        test_check(time.month >= 1 && time.month <= 12);
        test_check(time.day >= 1 && time.day <= 31);
        test_check(time.year >= 20);
    }

    rtc_ioport_release(env, &rtc);

    return sel4test_get_result();
}

DEFINE_TEST(RTCCMOS001, "RTC/CMOS: read date and time through IOPort caps",
            test_rtc_cmos, true)

#endif /* CONFIG_ARCH_X86 */
