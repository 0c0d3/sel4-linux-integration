# Notas: driver de RTC/CMOS en userspace seL4 (x86_64 / pc99)

Alcance: investigación y test hechos leyendo el árbol compilado de seL4test en
`<sel4test-tree>` (sin modificarlo). Entregables en
`<build-work>/agents/rtc/`:

- `rtc_test.c` — test con `DEFINE_TEST` que pide caps de I/O port para
  0x70/0x71, lee la fecha/hora del CMOS, la convierte a decimal y valida
  rangos.
- `NOTES.md` — este documento.

Salvo que se diga lo contrario, las referencias `archivo:línea` son relativas
a `<sel4test-tree>/`. Las referencias a `rtc_test.c` son a
`<build-work>/agents/rtc/rtc_test.c`.

## 1. Plataforma

- x86_64, plataforma pc99: `build/kernel/gen_config/kernel/gen_config.h:9,14`.
- Consola serial en COM1 (0x3F8-0x3FF):
  `projects/util_libs/libplatsupport/plat_include/pc99/platsupport/plat/serial.h:12,17`.
- QEMU arranca la imagen con la máquina `pc` por defecto de
  `qemu-system-x86_64` (sin `-machine`): comando en
  `<build-work>/sel4-run11.log:1`. Ahí el RTC es el MC146818A del
  chipset PIIX3/ISA, accesible en 0x70/0x71.
- `libplatsupport` ya trae un driver de RTC para pc99:
  `projects/util_libs/libplatsupport/src/plat/pc99/rtc.c:17-18` define
  `CMOS_ADDRESS 0x70` y `CMOS_DATA 0x71`; API en
  `projects/util_libs/libplatsupport/plat_include/pc99/platsupport/plat/rtc.h:11-18,31`.
  Ese driver se apoya en `ps_io_port_ops`, no en caps de IOPort directas;
  sirve como referencia de los registros, pero no se usa en el test.

## 2. Registros CMOS usados

| Reg | Uso | Notas |
|-----|-----|-------|
| 0x00 | segundos | BCD o binario |
| 0x02 | minutos | |
| 0x04 | horas | bit 7 = PM en modo 12 h |
| 0x07 | día del mes | |
| 0x08 | mes | |
| 0x09 | año | dos dígitos |
| 0x0A | reg. A | bit 7 = UIP (update in progress) |
| 0x0B | reg. B | bit 1 = 24 h, bit 2 = binario, bit 7 = SET |
| 0x32 | siglo | convención habitual (ACPI FADT `century`) |

Registro B: bit 1 `1 = 24 h / 0 = 12 h`, bit 2 `1 = binario / 0 = BCD`,
bit 7 `1 = SET` (registros congelados). Registro A: bit 7 `UIP`, se pone
durante la actualización periódica ( ~2 ms cada segundo).

La implementación de referencia en el árbol usa exactamente estos registros
(salvo el siglo, que recibe por parámetro):
`projects/util_libs/libplatsupport/src/plat/pc99/rtc.c:56-72` (lectura),
`:98-119` (conversión BCD y 12/24 h), `:134-143` (siglo desde ACPI).

## 3. APIs del kernel

- `seL4_X86_IOPort` y `seL4_X86_IOPortControl` son alias de `seL4_CPtr`:
  `kernel/libsel4/arch_include/x86/sel4/arch/types.h:17-18`.
- Cap global de control en bootinfo: `seL4_CapIOPortControl = 7`
  `kernel/libsel4/include/sel4/bootinfo_types.h:22`.
- `seL4_X86_IOPort_In8/Out8` generados en
  `build/libsel4/include/interfaces/sel4_client.h`:
  struct de retorno `seL4_X86_IOPort_In8` en `:91-95`, `In8` en `:1344-1385`,
  `Out8` en `:1518-1553`.
- Kernel: `ensurePortOperationAllowed` valida que el puerto esté dentro del
  rango de la cap (`kernel/src/arch/x86/object/ioport.c:33-50`);
  `isIOPortRangeFree` consulta el bitmap global de rangos ya emitidos
  (`:57-88`); la emisión desde IOPortControl está en `:103-167` y las
  invocaciones In/Out en `:215-292`.

Consecuencia: 0x70 y 0x71 se pueden pedir por separado (cada In/Out valida
`port` contra `[first_port, last_port]` de la cap). Una sola cap 0x70-0x71
también cubriría ambos puertos; el test pide dos caps separadas porque así lo
pide la consigna y para ejercitar el rango unitario.

## 4. Obtención de las caps en el framework

Igual que en `pci_personality.c` (`projects/sel4test/apps/sel4test-tests/src/tests/pci_personality.c:64-114`):

1. `simple_get_IOPort_cap(&env->simple, start, end, root, dest, depth)`
   `projects/seL4_libs/libsel4simple/include/simple/simple.h:326-336`.
2. `arch_simple_get_IOPort_cap`
   `projects/seL4_libs/libsel4simple/arch_include/x86/simple/arch/simple.h:104-118`.
3. En sel4test-tests, `arch_simple.IOPort_cap` apunta a `get_IOPort_cap`
   (`projects/sel4test/apps/sel4test-tests/src/arch/x86/arch.c:57-63`), que
   **solo autoriza el rango de COM1** (`arch.c:23-26`) y hace el RPC al driver
   (`arch.c:28-41`).
4. `env->rpc_client` está en `env_t`:
   `projects/seL4_libs/libsel4test/include/sel4test/test.h:38-77` (campos en
   `:44` y `:48`).
5. El driver atiende el pedido en
   `projects/sel4_projects_libs/libsel4rpc/src/server.c:58-83` y llama
   `simple_get_IOPort_cap` sobre su propio `simple_t`
   (`server.c:69`), que termina en
   `seL4_X86_IOPortControl_Issue(seL4_CapIOPortControl, ...)`.

Para 0x70/0x71 el paso 3 devuelve `seL4_RangeError`, así que
`rtc_get_ioport_cap` (`rtc_test.c:122-173`) hace el mismo RPC protobuf
`RpcMessage_ioport` que usa `arch.c`, con el rango real:
`projects/sel4_projects_libs/libsel4rpc/rpc.proto:58-61,73-80`,
`build/apps/sel4test-driver/sel4_projects_libs/libsel4rpc/rpc.pb.h:79-84,149-152`,
cliente en `projects/sel4_projects_libs/libsel4rpc/src/client.c:25-57`.
Es el mismo mecanismo que ya funciona en runtime para PCI
(`<build-work>/sel4-run11.log:1322-1333`, test `PCICONF0001`), lo que da
evidencia fuerte de que el fallback RPC emite caps correctamente.

## 5. Implementación del test

- `rtc_ioport_init` (`rtc_test.c:175-192`) pide 0x70 y 0x71 por separado y
  libera la primera si falla la segunda.
- `cmos_read` (`rtc_test.c:207-230`): `Out8(0x70, 0x80 | reg)` para seleccionar
  registro con NMI enmascarada y `In8(0x71)` para leer el dato.
- `rtc_wait_uip_clear` (`rtc_test.c:232-250`): sondeo acotado
  (`RTC_UIP_POLL_LIMIT = 100000`) del bit UIP; al agotarse devuelve
  `seL4_IllegalOperation` como código local de timeout (el enum `seL4_Error`
  no tiene timeout: `kernel/libsel4/include/sel4/errors.h:10-27`).
- `rtc_read_stable` (`rtc_test.c:287-321`): espera UIP=0, lee todo, espera de
  nuevo y vuelve a leer; acepta recién cuando las dos lecturas son iguales
  (`memcmp`), hasta `RTC_READ_ATTEMPTS = 10`. Evita agarrar un cambio de
  segundo en el medio.
- `rtc_convert` (`rtc_test.c:333-367`): BCD→decimal según bit 2 del registro
  B; 12 h→24 h según bit 1, sacando el bit PM (0x80) **antes** de interpretar
  el BCD, y tratando 12 AM = 0 h / 12 PM = 12 h; siglo 0x32 si queda en
  19..21, si no se asume 20xx.
- `test_rtc_cmos` (`rtc_test.c:369-409`) valida `segundos < 60`,
  `minutos < 60`, `horas < 24`, `mes 1..12`, `día 1..31`, `año >= 20`
  (dos dígitos), imprime la fecha y devuelve `sel4test_get_result()`
  (`projects/seL4_libs/libsel4test/include/sel4test/testutil.h:83`).
- `DEFINE_TEST(RTCCMOS001, ...)` en `rtc_test.c:411-412`, bajo
  `#ifdef CONFIG_ARCH_X86` (`rtc_test.c:34`), igual que `ioports.c` y
  `pci_personality.c`.

## 6. Riesgos y decisiones

1. **NMI.** El bit 7 del puerto 0x70 enmascara la NMI del sistema. Todas las
   lecturas lo ponen a 1 (`RTC_NMI_DISABLE`, `rtc_test.c:61,212-213`) para no
   habilitar/deshabilitar la NMI a mitad de un acceso. Al terminar,
   `rtc_ioport_release` (`rtc_test.c:194-205`) escribe 0x00 en 0x70 para
   dejarla habilitada, que es el estado normal de arranque. El estado previo
   **no se puede leer** (0x70 es write-only en esa función): se asume NMI
   habilitada. Si otro componente la había deshabilitado a propósito, este
   test la rehabilita. En QEMU el bit puede no estar modelado; en hardware
   real importa.
2. **Index masking 0x80.** El índice CMOS son solo los 7 bits bajos de 0x70.
   `cmos_read` hace `reg & 0x7F` además de `| 0x80`
   (`rtc_test.c:212-213`), así que registros como 0x0A no pisan el bit de NMI.
3. **UIP.** Leer la hora justo durante la actualización da valores mezclados
   (p.ej. 59 s del segundo anterior con 0 s del nuevo). Se espera UIP=0 y se
   exige doble lectura igual; el sondeo tiene tope para no colgarse si el RTC
   nunca baja UIP.
4. **Bit SET.** Si el BIOS dejara el registro B en modo SET, la hora queda
   congelada pero sigue siendo plausible: el test imprime una advertencia
   (`rtc_test.c:385-388`) pero no falla por eso.
5. **Modo 12 h.** El driver existente de platsupport convierte BCD antes de
   mirar el bit PM (`projects/util_libs/libplatsupport/src/plat/pc99/rtc.c:103-119`),
   con lo que en modo 12 h el bit PM se pierde y la hora puede quedar > 23.
   `rtc_convert` lo hace en el orden correcto.
6. **Registro de siglo.** 0x32 no está garantizado; si QEMU/BIOS no lo
   implementa devuelve 0/0xFF y se asume 20xx. El chequeo obligatorio es sobre
   el año de dos dígitos (`>= 20`), así que no depende de esto.
7. **`seL4_RevokeFirst`.** Si otro componente ya reclamó 0x70/0x71, el kernel
   rechaza la emisión (`kernel/src/arch/x86/object/ioport.c:146-149`). No se
   encontraron usuarios de 0x70/0x71 en este árbol (solo el driver de
   platsupport, que no se instancia en sel4test-driver).
8. **Restricción de `arch.c`.** Sin el fallback RPC el test no conseguiría
   las caps. El fallback depende del protocolo interno `RpcMessage_ioport`
   (estable dentro de este árbol). Generalizar `get_IOPort_cap` elimina la
   dependencia.
9. **Validación incompleta a propósito.** Solo se chequean rangos: no se
   valida día contra mes (p.ej. 31 de febrero), año bisiesto ni día de la
   semana. Tampoco se valida explícitamente que los dígitos BCD sean válidos;
   los rangos atrapan la mayoría de los casos.
10. **Carrera con otro acceso al CMOS.** La NMI y el índice son estado global;
    si otro hilo/core usara 0x70/0x71 en paralelo habría interferencia. En el
    entorno de sel4test el test corre solo.

## 7. Integración

- Copiar `rtc_test.c` como
  `projects/sel4test/apps/sel4test-tests/src/tests/rtc_personality.c`.
- No hace falta tocar el `CMakeLists.txt`: hace glob de `src/tests/*.c`
  (`projects/sel4test/apps/sel4test-tests/CMakeLists.txt:17-28`) y ya linkea
  `sel4rpc` (`:42-58`).
- Recompilar en el build existente: `cd <sel4test-tree>/build && ninja`
  (el árbol de build ya tiene todo configurado).
- Mejora pendiente (no hecha porque el árbol es de solo lectura para esta
  tarea): generalizar `get_IOPort_cap` en `arch.c` para autorizar también
  0x70/0x71 (o exponer rangos por init data). Con eso alcanza con
  `simple_get_IOPort_cap` y el fallback RPC queda como red de seguridad.
- Como todo el cuerpo está bajo `CONFIG_ARCH_X86`, en otras plataformas el
  archivo compila vacío.

## 8. Verificación realizada

- Sintaxis con `gcc -fsyntax-only` usando los FLAGS e INCLUDES reales del
  target `sel4test-tests` tomados del bloque de `pci_personality.c.obj`
  (`build/build.ninja:5895-5903`; regla en
  `build/CMakeFiles/rules.ninja:839`), agregando
  `-I.../sel4test-tests/src/tests -I.../sel4test-tests/src` para que
  `#include "../helpers.h"` resuelva desde la ubicación externa del archivo.
  Resultado: **OK, sin errores**. También se compiló a objeto (`gcc -c -o
  <work>/rtc_test.o`) con los mismos flags: **OK**.
- Con `-Wall -Wextra` aparecen solo warnings del framework, no del test:
  parámetro sin usar en `projects/seL4_libs/libsel4test/include/sel4test/test.h:207`
  y el cast de tipo de función que genera `DEFINE_TEST` (`test.h:148`).
- La lógica de conversión (`rtc_convert`) se validó aparte con un harness
  nativo descartable en `<work>/rtc-hostcheck/check.c`: BCD/24 h,
  BCD/12 h (12 AM, 12 PM, 1 AM, 1 PM), binario/24 h y siglo inválido 0xFF.
  Todos los casos dieron el resultado esperado.
- No se ejecutó en QEMU: hacerlo requeriría modificar el árbol de trabajo o
  recompilar una copia completa. La lógica In/Out es la misma que usa
  `projects/sel4test/apps/sel4test-tests/src/tests/pci_personality.c` (que sí
  pasa en runtime) y la de
  `projects/seL4_libs/libsel4platsupport/src/arch/x86/io_port_ops.c:21-67,69-106`.

## 9. Confianza

- Compilación/sintaxis con flags reales: **alta** (verificado con el comando
  exacto del build).
- Obtención de caps en runtime: **alta** por el fallback RPC, que ya funciona
  para PCI en la misma imagen (`sel4-run11.log:1322-1333`); **alta** una vez
  generalizado `arch.c`.
- Semántica de registros CMOS y conversión BCD/12-24 h: **alta** (contrastada
  con la implementación de platsupport y el documento del MC146818A).
- Valores de runtime en QEMU: **alta** para hora/fecha y registro B; **media**
  para el registro de siglo 0x32 (puede no estar implementado; el test no
  depende de él).
- Manejo de NMI: **media** (el estado previo no es legible; se restaura al
  default habilitado asumido).
