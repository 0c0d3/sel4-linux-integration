# Notas: driver de userspace del PIT (Intel 8254) en seL4 x86_64 / QEMU pc99

Alcance: investigación y test hechos leyendo el árbol compilado de seL4test en
`<sel4test-tree>` (sin modificarlo). Entregables en
`<build-work>/agents/pit/`:

- `pit_test.c` — test con `DEFINE_TEST` que obtiene caps de I/O port para
  0x40-0x43, programa el canal 2 del PIT en modo one-shot, hace read-back del
  contador, espera 100 ms con el timer del framework, vuelve a leer y
  restaura el estado previo.
- `NOTES.md` — este documento.

Todas las referencias `archivo:línea` son relativas a `<sel4test-tree>/`
salvo las de QEMU, que son del código fuente de QEMU 8.2.2 (ver §3.4).

## 1. Plataforma

- x86_64, plataforma pc99, kernel de 64 bits:
  `build/kernel/gen_config/kernel/gen_config.h:9,14,16`.
- Sin MCS, sin VT-x, sin IOMMU, con IOAPIC y sin PIC:
  `build/kernel/gen_config/kernel/gen_config.h:71,90,91,99,101`.
- El servicio de timer del framework está habilitado (`CONFIG_HAVE_TIMER`):
  `build/apps/sel4test-driver/gen_config/sel4test-driver/gen_config.h:3`.
- Consola en COM1 (0x3F8-0x3FF):
  `projects/util_libs/libplatsupport/plat_include/pc99/platsupport/plat/serial.h:12,17`.

## 2. Caps de I/O port: framework, RPC y kernel

### 2.1 Camino normal en los tests

- `simple_get_IOPort_cap()` termina en `get_IOPort_cap()` de
  `projects/sel4test/apps/sel4test-tests/src/arch/x86/arch.c:18`.
- Esa función **solo autoriza el rango de COM1**: si `start_port` no cae en
  COM1 devuelve `seL4_RangeError` (`arch.c:23-26`).
- Para COM1 arma un `RpcMessage_ioport_tag` y llama `sel4rpc_call()` hacia
  sel4test-driver (`arch.c:28-41`).
- El `simple_t` de los tests queda enganchado con esa función en
  `arch.c:60`; `env->rpc_client` es el canal RPC (`sel4test/test.h:48`).

### 2.2 Fallback por RPC (lo que usa este test)

`pci_personality.c` ya resolvió el caso general:
`projects/sel4test/apps/sel4test-tests/src/tests/pci_personality.c:64-114`.
Si `simple_get_IOPort_cap()` devuelve `seL4_RangeError`, manda el mismo
`RpcMessage_ioport_tag` pero con el rango real, y recibe la cap en el slot
reservado (`pci_personality.c:91-111`). `pit_test.c` hace exactamente eso
para 0x40-0x43.

Del lado del driver:

- `sel4rpc_handle_ioport()`:
  `projects/sel4_projects_libs/libsel4rpc/src/server.c:58-83`. Llama
  `simple_get_IOPort_cap()` con el `simple_t` del driver y devuelve la cap
  por IPC (`server.c:69-78`).
- Mensaje `IOPortMessage {start, end}`:
  `projects/sel4_projects_libs/libsel4rpc/rpc.proto:58-61` y campo
  `ioport = 4` en `rpc.proto:78`.
- El `simple_t` por defecto del driver usa
  `simple_default_get_IOPort_cap()`:
  `projects/seL4_libs/libsel4simple-default/src/arch/x86/default.c:69-72`,
  que es `seL4_X86_IOPortControl_Issue(seL4_CapIOPortControl, ...)`.

### 2.3 Kernel

- `seL4_CapIOPortControl` es la cap global de control:
  `kernel/libsel4/include/sel4/bootinfo_types.h:22`.
- El kernel la crea en boot: `kernel/src/arch/x86/kernel/boot.c:161-165`.
- Interfaz `seL4_X86_IOPortControl_Issue` y `seL4_X86_IOPort`
  (In8/In16/In32/Out8/Out16/Out32):
  `kernel/libsel4/arch_include/x86/interfaces/object-api-arch.xml:573-623`
  y `625-761` (In8 en 626, Out8 en 698).
- `Issue` verifica que el rango esté libre en el bitmap global
  (`kernel/src/arch/x86/object/ioport.c:57-88` y `139-150`); si está libre
  marca los bits y emite la cap (`ioport.c:90-99`). Al revocar/eliminar la
  cap se libera el rango (`ioport.c:52-55`).
- Las invocaciones In/Out verifican que el puerto caiga dentro de la cap:
  `ioport.c:33-50`, implementación en `169-196` (In) y `198-213` (Out),
  decodificación en `215-292`.

## 3. El PIT 8254

### 3.1 Puertos y comando

Definidos en `projects/util_libs/libplatsupport/plat_include/pc99/platsupport/plat/pit.h:19-22`:

- 0x40/0x41/0x42: canales 0/1/2; 0x43: registro de comando.
- Frecuencia base: 1.193182 MHz.
- El driver del framework está en
  `projects/util_libs/libplatsupport/src/plat/pc99/pit.c`:
  constantes en `18-36`, `set_pit_mode` en `39-44`, programación en `46-81`,
  cancelación en `85-91`, lectura por latch en `93-116`, timeout en `118-122`.
  Usa **solo el canal 0**.

Formato del byte de comando (`0x43`):
`canal[7:6] | acceso[5:4] | modo[3:1] | BCD[0]`.
`acceso`: 0 = latch, 1 = LSB, 2 = MSB, 3 = LSB y después MSB.

Para el canal 2 en modo 0 (one-shot) con acceso LSB/MSB el byte es **0xB0**.
El 0xB6 que sugiere el enunciado corresponde al **modo 3** (onda cuadrada):
`10 11 011 0`. El test usa 0xB0 porque el modo 0 tiene una semántica más
simple de verificar (cuenta hasta el terminal count y no se recarga solo).

### 3.2 Read-back (solo 8254, no 8253)

Comando `11 D5 D4 canal[3:1] 0`:

- D5 = 0: latch del contador (1: no).
- D4 = 0: latch del estado (1: no).
- D3:D1: máscara de canales (D1 = canal 0 … D3 = canal 2).

Por eso, para el canal 2:

- **0xE8** = solo estado (D5=1, D4=0, máscara=1<<3).
- **0xD8** = solo contador (D5=0, D4=1, máscara=1<<3).
- **0xC8** = ambos; al leer el puerto primero viene el estado y después
  LSB/MSB del contador.

`pit_test.c` usa 0xE8 para el estado y 0xD8 para el contador (el enunciado
pedía 0xE8 para "estado + contador"; 0xE8 en realidad latcha solo el estado
según el datasheet). El byte de estado es:
`OUT[7] | NULL COUNT[6] | acceso[5:4] | modo[3:1] | BCD[0]`.

### 3.3 Canal 2 y compuerta

El canal 2 es el del speaker. Su compuerta (GATE) está conectada al bit 0 del
puerto 0x61 (PPI port B). El test **no** pide cap de 0x61, así que no toca esa
compuerta; en QEMU eso no impide que el contador decremente (ver §3.4), pero
en hardware real el contador se quedaría parado. Está documentado como
riesgo en §6.

### 3.4 Comportamiento en QEMU 8.2.2

QEMU instalado: `qemu-system-x86_64 --version` → 8.2.2 (Ubuntu/Debian).
Código fuente consultado (v8.2.2, `raw.githubusercontent.com/qemu/qemu`):

- `hw/timer/i8254.c:52-72` `pit_get_count()`: para los modos 0/1/4/5 calcula
  `(count - ticks_transcurridos) & 0xffff` y **no mira la compuerta**. O sea,
  el canal 2 decrementa igual aunque GATE esté en 0.
- `hw/timer/i8254.c:126-190` `pit_ioport_write()`: implementa el read-back
  (líneas 137-157) con la polaridad del datasheet
  (`!(val & 0x20)` latcha contador, `!(val & 0x10)` latcha estado).
- `hw/timer/i8254.c:194-250` `pit_ioport_read()`: devuelve estado latcheado,
  contador latcheado o una lectura directa según el estado.
- `hw/timer/i8254_common.c:159`: al reset, `s->gate = (i != 2)`, es decir el
  canal 2 arranca con GATE=0.
- `hw/audio/pcspk.c:149-160`: al escribir 0x61 se llama
  `pit_set_gate(pit, 2, gate)` (`pcspk.c:156`), pero para el modo 0
  `hw/timer/i8254.c:78-113` no hace nada con la compuerta salvo guardarla.

## 4. Timer del framework y `sel4test_sleep`

- `init_timer()` del driver: `projects/sel4test/apps/sel4test-driver/src/main.c:174-194`
  inicializa el `ltimer` y el timer manager.
- `ltimer_default_init()` prefiere **HPET** y sólo cae a PIT si el HPET no
  está disponible:
  `projects/util_libs/libplatsupport/src/plat/pc99/ltimer.c:432-449`
  (`_ltimer_default_describe`) y `358-372`.
- Si usa HPET y su IRQ es 2, el driver desactiva el PIT antes de arrancar
  el HPET: `ltimer.c:325-348`. En QEMU pc hay HPET, así que el PIT queda
  libre en runtime; igualmente el test usa el canal 2 para no chocar con
  el canal 0 si algún día corre sin HPET.
- `sel4test_sleep(env, ns)`: `projects/sel4test/apps/sel4test-tests/src/helpers.c:460-478`.
  Manda un `SEL4TEST_TIME_TIMEOUT` relativo por `env->endpoint`
  (`helpers.c:418-440`) y espera en `env->timer_notification`. Es una
  interfaz de un solo esperador a la vez (comentario en `helpers.c:462-471`).
- Declaración: `projects/seL4_libs/libsel4test/...` no; en
  `projects/sel4test/apps/sel4test-tests/src/helpers.h:159`.

## 5. Diseño del test

`pit_test.c` (nombre de test `PIT0001`, tipo BASIC, habilitado solo con
`CONFIG_HAVE_TIMER`):

1. `pit_ioport_cap()`: pide 0x40-0x43 con `simple_get_IOPort_cap()`; ante
   `seL4_RangeError` cae al RPC del driver (§2.2).
2. `pit_save_channel()`: lee estado (0xE8) y contador (0xD8, con la cantidad
   de bytes según el modo de acceso guardado) del canal 2.
3. Programa 0xB0 (canal 2, LSB/MSB, modo 0, binario) y escribe el conteo
   0xFFFF (LSB y MSB).
4. Primer read-back: verifica `contador <= 0xFFFF`, `contador >= 0xFFFF/2`
   (todavía cuenta desde nuestro valor, no expiró) y que el modo de acceso
   leído sea LSB/MSB.
5. `sel4test_sleep(env, 100 ms)`.
6. Segundo read-back: verifica que el contador cambió y que OUT está en 1
   (en modo 0, 100 ms > 54.9 ms = 0xFFFF ticks, así que ya hubo terminal
   count).
7. Restaura el estado guardado y libera la cap.

Se eligió el canal 2 (speaker) para no tocar el canal 0, que es el que usa
el driver del PIT del framework si no hay HPET (§4).

## 6. Riesgos

- **PIT compartido con el sistema.** El canal 2 es del speaker; el canal 0
  es el timer del framework. Si el sistema usa PIT como timer y este test
  reprograma el canal 0, `sel4test_sleep` (y todo el suite) se rompe. Por eso
  se usa el canal 2 y se restaura su estado.
- **Compuerta del canal 2 (0x61 bit 0).** En hardware real, con GATE=0 el
  contador del canal 2 no decrementa y el test fallaría en el chequeo
  `count2 != count1`. QEMU no lo modela para el modo 0 (§3.4), que es el
  entorno objetivo. Para hardware real habría que pedir también cap de
  0x61, poner el bit 0 y restaurarlo.
- **Carrera por el rango 0x40-0x43.** El driver del timer pide y libera la
  cap del PIT por cada acceso (`projects/seL4_libs/libsel4platsupport/src/arch/x86/io_port_ops.c:21-106`).
  Si justo coincide con nuestro `Issue`, el kernel puede devolver
  `seL4_RevokeFirst` (rango ocupado). Con HPET como timer no pasa; en un
  sistema sin HPET habría que reintentar.
- **Read-back solo en 8254.** Un 8253 original no soporta el comando de
  read-back; el test asumiría 8254 (QEMU y los PCs modernos lo son).
- **Restauración best-effort.** Se reprograma el valor *latcheado* (no el
  valor original cargado), no se puede restaurar un canal que nunca fue
  programado, y un canal en modo 3 con conteo impar no queda exactamente
  igual. Documentado en `pit_restore_channel()` (`pit_test.c:189-230`).
- **Wrap del contador.** El contador de 16 bits da la vuelta cada 54.9 ms.
  Con 100 ms de espera el valor leído es distinto salvo que el sleep se
  atrase casi exactamente un múltiplo de 54.9 ms; el chequeo de OUT
  acompaña para reducir el falso negativo.
- **`sel4test_sleep` de un solo esperador.** Otro hilo del test no debe
  dormir en paralelo (comentario en `helpers.c:462-471`).

## 7. Integración

- Copiar `pit_test.c` a
  `projects/sel4test/apps/sel4test-tests/src/tests/pit_test.c`.
- No hace falta tocar CMake: el `CMakeLists.txt` del target hace glob de
  `src/tests/*.c` (`projects/sel4test/apps/sel4test-tests/CMakeLists.txt:17-28`).
- Recompilar la imagen `sel4test-driver-image-x86_64-pc99` y correr QEMU con
  el `simulate` del build. El test aparece como `PIT0001` en el suite.
- El archivo tiene guard `#ifdef CONFIG_ARCH_X86`, igual que
  `pci_personality.c:25` e `irq_personality.c:30`.

## 8. Verificación de sintaxis

Se usaron los FLAGS/INCLUDES reales del target `sel4test-tests` para
`src/tests/ioports.c`, tomados de `build/build.ninja:5814-5822`:

```
FLAGS    = -m64 -D__KERNEL_64__ -march=nehalem -g -std=gnu11 -nostdinc -fno-pic
           -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables
           -ftls-model=local-exec -mtls-direct-seg-refs
INCLUDES = (las ~80 rutas -I del target, + -isystem .../musllibc/build-temp/stage/include)
```

Comando (espejo en `.check/` con symlinks a `helpers.h` y `test.h` para que
funcione el `#include "../helpers.h"`):

```
gcc $FLAGS $INCLUDES -fsyntax-only src/tests/pit_test.c
```

Resultado: **sin errores ni warnings**. Con `-Wall -Wextra` el único warning
viene del macro `DEFINE_TEST` de
`projects/seL4_libs/libsel4test/include/sel4test/test.h:148`
(cast de puntero a función), que afecta a todos los tests por igual.

## 9. Confianza y problemas abiertos

- **Sintaxis / API**: alta. Compila con los flags reales del target.
- **Semántica en QEMU**: alta para el read-back y el decremento; verificada
  contra el código de QEMU 8.2.2 (§3.4).
- **Pase en ejecución**: media-alta. El punto más frágil es la carrera por
  el rango de puertos si el PIT fuera el timer del sistema (no es el caso con
  HPET en QEMU pc) y el wrap del contador.
- **Hardware real**: media-baja por la compuerta del canal 2 (§6).
- Abierto: si se quisiera soportar hardware real, agregar el manejo de 0x61;
  si se quisiera cubrir también el canal 0, coordinar con el timer del
  framework (`sel4test_timer_reset`) antes de reprogramarlo.
