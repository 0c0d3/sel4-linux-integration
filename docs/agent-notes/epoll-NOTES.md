# Módulo epoll sobre notificaciones seL4

Test `EPOLL0001`: implementación en espacio de usuario de un `epoll` con
`add` / `del` / `wait` y semántica *level-triggered* sobre 3 fuentes de eventos.

Archivo: `<build-work>/agents/epoll/epoll_test.c` (no integrado al árbol
compartido; ver "Integración").

## Por qué así: modelo

seL4 no tiene `epoll` ni un primitivo para fusionar notificaciones en el kernel.
Lo que sí existe es la notificación (`notification`), cuyo word es el OR de los
badges de todas las señales recibidas mientras nadie esperaba
(`kernel/src/object/notification.c:62` `sendSignal`, `:182-187` acumulación en
estado `Active`, `:234-240` `receiveSignal` devuelve el word y pasa a `Idle`).

El test modela un conjunto epoll como:

- una notificación del conjunto (`ep_ntfn`) sobre la que el waiter hace
  `seL4_Poll` / `seL4_Wait`;
- una máscara de interés (`registered`), un bit de badge por fuente;
- una ruta por fuente (`route[i]`): un cap badged que decide a qué notificación
  van los eventos de esa fuente.

`epoll_add()` mintea un cap badged a `ep_ntfn` en la ruta de la fuente;
`epoll_del()` repone la ruta a la notificación propia de la fuente
(`source_ntfn[i]`). Es el equivalente a entregar a un driver un cap badged al
registrar y quitárselo al desregistrar: mientras no está registrada, la fuente
no puede físicamente pisar el word del conjunto, por eso `seL4_Poll` sobre
`ep_ntfn` devuelve vacío de verdad (no es un simple filtrado posterior).

`wait`/`poll` acumulan los bits pendientes en `ready` y los siguen devolviendo
hasta `epoll_clear()`: eso es el comportamiento *level-triggered* (en Linux el
evento se reporta de nuevo mientras la fuente siga lista). `del` limpia el bit
correspondiente de `ready`.

## APIs usadas

- `seL4_Signal` / `seL4_Poll` (= `seL4_NBRecv`) / `seL4_Wait` (= `seL4_Recv`)
  sobre notificaciones. `Poll` sobre notificación vacía deja badge 0
  (`kernel/src/kernel/thread.c:300` `doNBRecvFailedTransfer`).
- VKA: `vka_alloc_notification_leaky` (`vka/object.h:247,260`),
  `vka_cspace_alloc_path` (`vka/vka.h:177`), `vka_cspace_make_path`
  (`vka/vka.h:156`), `vka_cspace_free` (`vka/vka.h:189`),
  `vka_cnode_mint` / `vka_cnode_delete` (`vka/capops.h:53` / `:44`).
- Framework de test: `DEFINE_TEST` (`libsel4test/include/sel4test/test.h:143-153`),
  `test_eq` (`:274`), `test_assert` (`:222`),
  `sel4test_get_result` (`libsel4test/include/sel4test/testutil.h:83`).
  El test se registra en la sección ELF `_test_case` (`test.h:144`).

## Referencias leídas del árbol

- `src/tests/linux_personality.c:216-267` (`LEPOL0001`): multiplexado por
  badge. Mintea dos caps badged del mismo endpoint (`:230-234`), dos hilos
  emisores (`:236-242`) y recibe por badge (`:245-258`).
- `src/tests/nbwait.c:26-131` (`NBWAIT0001`): `seL4_Poll` sobre notificación
  vacía da badge 0 (`:74-76`), `seL4_Signal` (`:79`), `Poll` devuelve el badge
  (`:82-83`), segundo `Poll` vacío (`:86-87`); mint de notificación con badge
  (`:64-68`) y `seL4_TCB_BindNotification` (`:49`).
- `src/tests/binding.c:18-25` (`badge_endpoint`), `:56` bind de notificación,
  `:66` `seL4_Wait` sobre endpoint, `:117` `seL4_Wait` sobre notificación.
- `src/helpers.h:34-49` (`helper_thread_t`) y `:54/:87/:94/:97` (crear,
  arrancar, esperar y limpiar hilos). No se usan en este test: no hacen falta
  hilos auxiliares, todo corre en el hilo del test.

## Integración

1. Copiar `epoll_test.c` a
   `projects/sel4test/apps/sel4test-tests/src/tests/` del árbol de build.
   No se hizo: la regla 1 prohíbe tocar `<sel4test-tree>`.
2. No hace falta tocar el build: `CMakeLists.txt:15-26` usa
   `file(GLOB ... src/tests/*.c ...)`.
3. El driver descubre los tests en la sección `_test_case` del ELF y los filtra
   por `CONFIG_TESTPRINTER_REGEX` (`apps/sel4test-driver/src/main.c:313-330`).
   Ejecutar con un regex que matchee `EPOLL0001`.
4. El `#include "../helpers.h"` es el mismo patrón que el resto de tests.

## Verificación realizada

Sólo chequeo sintáctico: `gcc -fsyntax-only` ejecutado desde
`<build-work>/agents/epoll` con los `FLAGS`/`INCLUDES` exactos de
`build.ninja` (target x86_64/pc99, kernel no-MCS), más un `-I` extra para que
resuelva `../helpers.h`, y `-Wall -Wextra`. Resultado: OK. Único warning: el
cast de puntero a función de la macro `DEFINE_TEST` (`test.h:148`), inherente al
framework y ausente con los flags reales del build (sin `-Wextra`). No se
escribió nada en el árbol compartido ni se ejecutó en QEMU.

## Riesgos

- **Semántica**: el kernel no conoce el interest set. Si una fuente conserva un
  cap badged a `ep_ntfn` después de `del`, sus señales sí despertarían al
  waiter. El test lo evita porque `del` re-enruta el cap; es una decisión de
  diseño documentada, no una garantía del kernel.
- **Bloqueo**: `epoll_wait` usa `seL4_Wait`. Si un fallo impide la señal previa,
  el test queda colgado hasta el timeout externo del runner. Alternativa
  fail-fast: usar `seL4_Poll` también ahí.
- **Level-triggered**: `ready` persiste a propósito; si no se drena con
  `epoll_clear`, un evento nuevo se ve enmascarado en la devolución (aunque el
  word del kernel ya se haya consumido).
- **Fugas**: las notificaciones son `*_leaky` (igual que
  `linux_personality.c`); las rutas de cspace sí se liberan al final.
- **MCS**: el build verificado es no-MCS (`KernelIsMCS=OFF`). En un kernel MCS
  el wait sobre notificación involucra scheduling contexts; no se probó.
- **Badges**: se usan 3 bits (`1, 2, 4`), seguro en palabras de 32/64 bits.

## Confianza

- **Alta** en que compila (sintaxis verificada con los flags reales) y en la
  semántica de notificaciones (leída en el código del kernel).
- **Media** en la ejecución: no se corrió en QEMU; el flujo `add`/`del`/`wait`
  está razonado sobre la semántica no-MCS pero no observado.

## Problemas abiertos

- Ejecutar `EPOLL0001` en QEMU una vez integrado al árbol para validar el flujo
  completo.
- Decidir si se prefiere un modelo de *masking* puro del interest set (más
  parecido a Linux, pero `seL4_Poll` crudo vería bits de fuentes no registradas)
  o el re-routing actual (verificable con `seL4_Poll`).
- Probar bajo kernel MCS.
