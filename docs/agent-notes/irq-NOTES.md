# Entrega de IRQ a userspace seL4 (COM1 / QEMU pc99, x86_64)

Fecha: 2026-12-08
Árbol de referencia: `<sel4test-tree>` (seL4test x86_64, `CONFIG_IRQ_IOAPIC=1`,
`CONFIG_IRQ_PIC` deshabilitado, `CONFIG_HAVE_TIMER=1`, kernel no-MCS, 1 core).

Entregables:

- `irq_test.c`: test drop-in para `projects/sel4test/apps/sel4test-tests/src/tests/`.
- `NOTES.md`: este documento.

No se modificó nada dentro de `<sel4test-tree>`.

---

## 1. Resumen del flujo implementado

`irq_test.c` implementa `IRQ0001`:

1. Asigna una notification y acuña dos copias con badge:
   - `IRQ_BADGE` (bit 0), entregada al IRQ handler.
   - `TIMEOUT_BADGE` (bit 1), entregada por un hilo auxiliar que duerme con el
     timer del framework.
2. Obtiene un IRQ handler cap para COM1 (IRQ 4):
   - si `simple_get_irq_ctrl(&env->simple) != seL4_CapNull`, invoca
     `seL4_IRQControl_Get` / `seL4_IRQControl_GetIOAPIC` directamente;
   - si no, pide la IRQ por RPC a `sel4test-driver` (que sí tiene
     `seL4_CapIRQControl`), usando `RpcMessage`/`IrqAllocMessage_simple`.
3. `seL4_IRQHandler_SetNotification(irq, ntfn_badged)` y `Ack` inicial.
4. Obtiene el rango de IOPorts de COM1 (0x3f8-0x3ff) por RPC
   (`simple_get_IOPort_cap`) y habilita la interrupción THRE del 16550
   (`IER |= 0x02`). Con el transmisor vacío, el UART levanta IRQ 4 de inmediato.
5. `seL4_Wait(ntfn, &badge)`. El hilo auxiliar hace `sel4test_sleep(100 ms)` y
   `seL4_Signal(timeout_ntfn)`, de modo que el wait tiene un timeout lógico y
   no puede quedar bloqueado para siempre (ver riesgos).
6. Restaura `IER`, lee `IIR` (limpia THRE), hace `seL4_IRQHandler_Ack` y
   verifica el badge. Devuelve `sel4test_get_result()`.

---

## 2. APIs con ubicación (file:line)

### libsel4 (generado en el build)

`<sel4test-tree>/build/libsel4/include/interfaces/sel4_client.h`

- `seL4_IRQControl_Get`: 4754
- `seL4_IRQControl_GetIOAPIC`: 1693 (el último argumento se envía en MR6)
- `seL4_IRQHandler_Ack`: 4808
- `seL4_IRQHandler_SetNotification`: 4862
- `seL4_IRQHandler_Clear`: 4916
- `seL4_X86_IOPort_In8` / `Out8`: 1344 / 1518

`seL4_CapIRQControl = 4`:
`<sel4test-tree>/kernel/libsel4/include/sel4/bootinfo_types.h:19`.

### Kernel: lógica genérica

`<sel4test-tree>/kernel/src/object/interrupt.c`

- `decodeIRQControlInvocation`: 23-76
  - rechazo con `seL4_RevokeFirst` si la IRQ ya está activa: 50-54
  - `invokeIRQControl`: 72
- `invokeIRQControl`: 78-84
  - `setIRQState(IRQSignal, irq)`: 80
  - `cteInsert(cap_irq_handler_cap_new(...))`: 81
- `decodeIRQHandlerInvocation`: 86-132
  - `IRQAckIRQ`: 89-92
  - `IRQSetIRQHandler` (valida que el cap sea notification con send): 94-120
  - `IRQClearIRQHandler`: 122-125
- `invokeIRQHandler_AckIRQ`: 134-165
  - `maskInterrupt(false, irq)` (desenmascara): 162
- `invokeIRQHandler_SetIRQHandler`: 167-175
  - `cteDeleteOne(irqSlot)` + `cteInsert(cap, slot, irqSlot)`: 173-174
- `handleInterrupt`: 200-280
  - `IRQSignal` → `sendSignal(ntfn, badge)`: 216-225
  - `maskInterrupt(true, irq)` tras señalizar: 231-235
  - `ackInterrupt(irq)` final (EOI al controlador): 279
- `isIRQActive`: 282-285
- `setIRQState`: 287-297 (actualiza `intStateIRQTable` y `maskInterrupt`)

### Kernel: x86 / IOAPIC

`<sel4test-tree>/kernel/src/arch/x86/object/interrupt.c`

- `Arch_checkIRQ`: 37-52 (sólo IRQs ISA con `CONFIG_IRQ_PIC`)
- `Arch_decodeIRQControlInvocation`: 69-188
  - exige `CONFIG_IRQ_IOAPIC`: 79-83
  - rango del índice de IRQ: 103-110 (`irq += irq_user_min`)
  - `seL4_RevokeFirst` si ya está activa: 112-116
  - **`vector = irq + IRQ_INT_OFFSET`**: 118 (el "vector" que pasa el usuario
    se interpreta como índice de IRQ, no como vector)
  - `ioapic_decode_map_pin_to_vector` + `invokeIssueIRQHandlerIOAPIC`: 139-145

`<sel4test-tree>/kernel/src/plat/pc99/machine/ioapic.c`

- `ioapic_mask`: 110-127 (enmascara/desenmascara el pin)
- `ioapic_map_pin_to_vector`: 171-193 (programa la RTE enmascarada: 184-192)

`<sel4test-tree>/kernel/include/plat/pc99/plat/machine.h`

- `IRQ_INT_OFFSET = 0x20`: 20
- `irq_isa_min = 0`, `irq_isa_max = 15`, `irq_user_min = 16`,
  `irq_user_max = 123`: 52-70

`<sel4test-tree>/kernel/src/arch/x86/kernel/boot_sys.c:400-406`:
`pic_remap_irqs` y, si `CONFIG_IRQ_IOAPIC`, `pic_disable()`
(`kernel/src/plat/pc99/machine/pic.c:31-36`). Por eso IRQ 4 llega sólo por IOAPIC.

### Framework sel4test / libs

- `struct env` (no tiene campo de IRQControl):
  `projects/seL4_libs/libsel4test/include/sel4test/test.h:38-77`.
- `basic_set_up` (caps copiados al proceso de test): 
  `projects/sel4test/apps/sel4test-driver/src/testtypes.c:185-262`;
  copia de caps 197-244; no se copia IRQControl.
- `sel4utils_process_init_cap`:
  `projects/seL4_libs/libsel4utils/src/process.c:722-741`.
  `seL4_CapIRQControl` no está contemplado → `seL4_CapNull`.
- Layout del CSpace del proceso hijo:
  `projects/seL4_libs/libsel4utils/include/sel4utils/process.h:62-91`
  (`SEL4UTILS_ASID_POOL_SLOT = 4`; ojo: es el mismo número que
  `seL4_CapIRQControl` en el CSpace inicial del root task).
- `simple_get_irq_ctrl`: `projects/seL4_libs/libsel4simple/include/simple/simple.h:418-421`.
- `simple_get_IOPort_cap`: `.../simple.h:327-336`.
- `simple_default_get_irq` (heurística IRQ→pin en x86):
  `projects/seL4_libs/libsel4simple-default/src/arch/x86/default.c:29-62`
  (IRQ 0 → pin 2; <16 edge/high; >=16 level/low).
- `simple_default_get_ioapic`: `.../default.c:13-26`.
- RPC de IRQ en el driver:
  `projects/sel4_projects_libs/libsel4rpc/src/server.c:85-148`
  - camino "simple" → `simple_get_IRQ_handler`: 116-128
  - error de vuelta: 138 (siempre `errorCode = 1`)
- Cliente RPC: `projects/sel4_projects_libs/libsel4rpc/src/client.c:25-62`.
- Mensajes IRQ: `projects/sel4_projects_libs/libsel4rpc/rpc.proto:22-55`.
- Timer del framework:
  - `sel4test_send_time_request`: `.../sel4test-tests/src/helpers.c:418-441`
  - `sel4test_sleep`: 460-470
  - `sel4test_periodic_start`: 480-483
  - `sel4test_timestamp`: 485-497
  - `sel4test_timer_reset`: 500-503
- Driver del timer:
  - `timeout_cb` (señaliza la notification del test): `.../sel4test-driver/src/timer.c:23-32`
  - `timeout`: 78-93
  - `timer_reset`: 96-103
- Uso directo de IRQControl en un test *bootstrap* (corre en el CSpace del driver):
  `projects/sel4test/apps/sel4test-driver/src/tests/interrupt.c:49`.
- Serial console sin IOPorts en userspace:
  `projects/seL4_libs/libsel4platsupport/src/common.c:221-254`
  (con `USE_SEL4_DEBUG_PUTCHAR` + `CONFIG_DEBUG_BUILD` no inicializa el UART).

---

## 3. Semántica de IRQ del kernel (lo importante)

1. **Obtención** (`IRQControl_Get*`): valida que la IRQ no esté activa
   (`isIRQActive`; si lo está → `seL4_RevokeFirst`), crea un `IRQHandler` cap en el
   slot destino y pone el estado en `IRQSignal`. `setIRQState` llama a
   `maskInterrupt(false, irq)`, es decir **la IRQ queda desenmascarada** al
   obtenerla.
2. **Binding**: `IRQHandler_SetNotification` inserta una copia del cap de
   notification (con su badge) en el nodo de IRQ del kernel. El badge que verá
   userspace es el del cap de notification inyectado, no el de la master cap.
3. **Llegada**: `handleInterrupt` señaliza la notification (badge) y **enmascara
   la IRQ** (`maskInterrupt(true)`), además de hacer el EOI del controlador.
   Mientras no se haga `Ack`, la IRQ no vuelve a llegar.
4. **Ack**: `IRQHandler_Ack` → `invokeIRQHandler_AckIRQ` → `maskInterrupt(false)`:
   **desenmascara**. Si la fuente de hardware sigue asertada, la IRQ se
   re-dispara; por eso el test desactiva `IER` y limpia `IIR` *antes* del Ack.
5. **x86/IOAPIC**: `seL4_IRQControl_GetIOAPIC(..., pin, ..., vector_arg)` no usa
   `vector_arg` como vector. El kernel calcula
   `irq = vector_arg + irq_user_min` (16) y `vector = irq + 32`, programa la RTE
   del pin a ese vector y crea el handler para el índice `irq`. El pin y el
   índice de IRQ son independientes.
6. **IRQ compartida**: el kernel no permite dos dueños. Segundo intento →
   `seL4_RevokeFirst` (genérico: `object/interrupt.c:50-54`; x86:
   `arch/x86/object/interrupt.c:112-116`). No hay IRQs compartidas en seL4 sin
   un multiplexor en userspace.
7. **Liberación**: al borrarse el `IRQHandler` cap, `deletedIRQHandler` pone el
   estado en `IRQInactive` y enmascara.

---

## 4. Integración en este árbol

- El proceso de test **no recibe** `seL4_CapIRQControl`:
  `basic_set_up` sólo copia page directory, root cnode, TCB, timer ntfn,
  domain, ASID pool/control, sched control (MCS), SMC, untypeds, fault endpoint
  y device frame (`testtypes.c:197-244`). `sel4utils_process_init_cap` devuelve
  `seL4_CapNull` para IRQControl (`process.c:722-741`).
- Por eso `irq_test.c` usa el camino RPC del driver
  (`libsel4rpc`), que es la vía "de framework" para llegar a IRQControl desde
  un test BASIC. El driver ejecuta `sel4rpc_handle_irq`
  (`server.c:85-148`) y allí `simple_get_IRQ_handler` con la `simple_t` real.
- En este build `CONFIG_IRQ_IOAPIC=1` y `CONFIG_IRQ_PIC` está off, así que
  `simple_default_get_irq(4)` termina en `seL4_IRQControl_GetIOAPIC` con
  pin 4, edge, active-high y vector_arg 4. El kernel crea el handler para
  `irq = 20` (vector 52) y programa la RTE del pin 4 al vector 52.
- Instalación: copiar `irq_test.c` a
  `projects/sel4test/apps/sel4test-tests/src/tests/` y recompilar (CMake lo
  levanta por glob; no requiere tocar `CMakeLists.txt`). El test está guardado
  por `CONFIG_ARCH_X86` y se habilita con `CONFIG_HAVE_TIMER`.

## 5. Riesgos y limitaciones

1. **IRQ compartida / ya activa**: si otro componente ya pidió IRQ 4 (o el
   vector 52), el kernel responde `seL4_RevokeFirst` y el test falla. En este
   árbol IRQ 4 está libre (COM1 se usa en modo polling / `DebugPutChar`), pero
   no está garantizado si se agregan drivers.
2. **El error se pierde por RPC**: `sel4rpc_handle_irq` devuelve siempre
   `errorCode = 1` ante cualquier fallo (`server.c:138`), así que desde el test
   no se distingue `RevokeFirst` de `InvalidArgument`/`RangeError`. El test
   reporta el fallo, no la causa exacta.
3. **Dependencia del RPC**: si el driver no atiende el RPC (p. ej. el server no
   está corriendo en ese lazo), `sel4rpc_call` puede bloquearse. Es el mismo
   mecanismo que usan los tests existentes de IOPorts.
4. **Timeout**: se implementa con un hilo auxiliar que duerme con el timer del
   framework y señaliza la misma notification con otro badge. `seL4_Wait`
   en sí no tiene timeout en seL4 no-MCS. Si el servicio de timer fallara, el
   helper no despertaría y el test podría colgarse; el harness termina el
   proceso. El test sólo se registra con `CONFIG_HAVE_TIMER`.
5. **Consola compartida**: COM1 es la consola de depuración. Se guarda/restaura
   `IER` y se limpia `IIR`, pero si el kernel escribe al UART entre la
   habilitación y el Ack, puede quedar más de un evento. El chequeo de badge es
   bit a bit (`badge & IRQ_BADGE`), así que badges coalescidos no rompen el
   test. Ante un fallo temprano, `IER` podría quedar modificado hasta el
   teardown del proceso.
6. **PIN de COM1**: se asume la convención de QEMU pc99 (COM1 = IOAPIC pin 4,
   edge, active-high). Si cambia la plataforma hay que parametrizarlo.
7. **Vector "arg" engañoso**: el último argumento de `seL4_IRQControl_GetIOAPIC`
   es un índice de IRQ (offset desde `irq_user_min`), no el vector IDT. El test
   pasa el mismo número de IRQ que usa el camino PIC para que ambos caminos
   coincidan.
8. **Slot 4 del CSpace**: llamar `seL4_IRQControl_Get(seL4_CapIRQControl, ...)`
   desde el proceso de test sería incorrecto: el slot 4 del proceso hijo es el
   ASID pool (`process.h:62-91`), no IRQControl. El test sólo usa
   `seL4_CapIRQControl` a través de `env->simple` (que devuelve `CapNull`) o del
   RPC.
9. **Latencia**: tras el IRQ, `wait_for_helper` espera hasta 100 ms a que el
   timeout expire. Es deliberado para no dejar hilos colgados.

## 6. Verificación y confianza

- **Compilación/sintaxis**: verificada con `gcc -fsyntax-only` usando exactamente
  los `FLAGS` e `INCLUDES` de `build.ninja` para `sel4test-tests`
  (`-m64 -D__KERNEL_64__ -march=nehalem -std=gnu11 -nostdinc ...`).
  Como el archivo usa `#include "../helpers.h"` (idioma de los tests del árbol),
  el chequeo se hizo sobre una copia idéntica en
  `agents/irq/.check/src/tests/`, con `helpers.h` y `test.h` enlazados.
  Resultado: OK. Con `-Wall -Wextra` sólo aparecen warnings de los macros del
  framework (`_Generic`/sign-compare y el cast de `DEFINE_TEST`), ninguno del
  código nuevo.
- **Semántica de kernel/APIs**: leída directamente del código del árbol
  (kernel, libsel4 generado, libs). Confianza alta.
- **Ejecución end-to-end**: NO ejecutada; no se permite modificar el árbol de
  trabajo. Confianza media: los puntos con más incertidumbre son el
  enrutamiento real IOAPIC pin 4 → UART en QEMU y el comportamiento exacto de
  THRE/IIR del 16550.

## 7. Problemas abiertos

- `env_t` no expone IRQControl; sería más limpio copiar `seL4_CapIRQControl` al
  proceso de test en `basic_set_up` y agregarlo a `test_init_data_t`, con lo
  cual el camino directo del test (ya implementado) se usaría sin RPC.
- El RPC de IRQ no propaga el error real del kernel (`errorCode` fijo en 1).
- No se ejecutó el test en QEMU; queda pendiente compilarlo dentro del árbol y
  correrlo.
