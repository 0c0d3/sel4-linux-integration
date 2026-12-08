# shm_test.c - memoria compartida POSIX entre dos procesos separados

## Archivos

- `shm_test.c` - test estilo seL4test (`DEFINE_TEST(LSHM0001, ...)`).
- `NOTES.md` - este documento.

Nada fuera de `<build-work>/agents/shm/` fue modificado. El árbol
`<sel4test-tree>` se usó sólo como fuente de lectura y de flags de
compilación.

## Idea del test

Equivalencia con POSIX:

| POSIX                  | seL4 (este test)                                              |
|------------------------|---------------------------------------------------------------|
| `shm_open()` / fd      | cap de frame en un CSpace                                      |
| `mmap(MAP_SHARED)`     | mapear el mismo frame en cada VSpace                            |
| `fork()`               | `create_helper_process()`: hijo con CSpace y VSpace propios    |
| `waitpid()`            | `wait_for_helper()` (IPC de finalización)                       |
| `close()`/`shm_unlink()`| borrado de caps / destrucción del proceso                       |

Flujo del test:

1. El padre crea un frame con `vspace_new_pages(&env->vspace, ...)` y escribe
   un header (`magic`) en él.
2. `create_helper_process(env, &helper)` crea un proceso real (no un thread).
3. `vspace_share_mem(&env->vspace, &helper.process.vspace, parent_addr, 1,
   seL4_PageBits, seL4_AllRights, 1)` mapea **el mismo frame** en el VSpace del
   hijo y devuelve el VA del hijo.
4. `start_helper(...)` arranca el hijo pasándole sólo el VA (como palabra) y
   datos planos. El hijo lee el `magic` del padre, escribe un patrón de 256
   bytes y un checksum.
5. `wait_for_helper()` bloquea hasta que el hijo terminó.
6. El padre verifica a través de su propio mapeo: `child_seen`, `child_sum` y
   cada byte del payload.
7. `cleanup_helper()` destruye el proceso hijo; el mapeo del padre se quita con
   `vspace_unmap_pages(..., VSPACE_PRESERVE)`.

## APIs usadas

- `vspace_new_pages()` - `projects/seL4_libs/libsel4vspace/include/vspace/vspace.h:533`.
- `vspace_share_mem()` - `vspace.h:120`; implementación en
  `projects/seL4_libs/libsel4vspace/src/vspace.c:69` (reserva en el vspace
  destino y llama a `vspace_share_mem_at_vaddr`).
- `sel4utils_share_mem_at_vaddr()` -
  `projects/seL4_libs/libsel4utils/src/vspace/vspace.c:830`: obtiene el cap del
  frame ya mapeado, lo copia con `vka_cnode_copy` y lo mapea en el page
  directory destino con `map_page` (`:878`).
- `vspace_unmap_pages()` / `VSPACE_PRESERVE` - `vspace.h:714` y `vspace.h:316`.
- `create_helper_process()` - declarado en
  `projects/sel4test/apps/sel4test-tests/src/helpers.h:60`, implementado en
  `helpers.c:222` -> `create_helper_process_custom_asid()` (`helpers.c:188`),
  que usa `sel4utils_configure_process_custom()`.
- `start_helper()` - `helpers.h:87`, `helpers.c:264`.
- `wait_for_helper()` - `helpers.c:357`.
- `cleanup_helper()` - `helpers.c:315`.
- Macros de test: `DEFINE_TEST` (`libsel4test/include/sel4test/test.h:153`),
  `test_assert` (`:222`), `test_eq` (`:274`).

## Por qué sí se puede mapear el frame en otro proceso

Cada proceso de `sel4utils` tiene su propio CSpace y su propio VSpace
(`sel4utils_process_t` en `libsel4utils/include/sel4utils/process.h:29-57`).
En seL4 un frame cap puede mapearse en distintos VSpace roots (el kernel
rechaza un segundo mapeo en el *mismo* VSpace, no en otro). La biblioteca ya
resuelve el caso con `vspace_share_mem`, y el árbol la usa exactamente así en
`src/tests/serial_server.c:489-492`:

```c
*target_vaddr = vspace_share_mem(from_vspace, to_vspace,
                                 (void *)ALIGN_DOWN((uintptr_t)page_list, BIT(seL4_PageBits)),
                                 1, seL4_PageBits,
                                 seL4_AllRights, true);
```

Detalle importante observado en el código: `vspace_share_mem_at_vaddr` copia el
cap del frame al CSpace administrado por `to_data->vka`
(`libsel4utils/src/vspace/vspace.c:864-871`). Ese vka es el mismo `env->vka` del
padre, porque `sel4utils_configure_process_custom` pasa `vka` a
`sel4utils_get_vspace` (`libsel4utils/src/process.c:525-526`). Es decir, el cap
duplicado queda en el CSpace del **padre**, no en el del hijo. Alcanza para
mapear en el page directory del hijo, que es lo que hace `map_page`; el hijo
accede a la página porque la mapping existe en su VSpace.

Si `vspace_share_mem` no estuviera disponible, la alternativa es la misma
secuencia con APIs más primitivas:

1. `vspace_reserve_range_aligned(&helper.process.vspace, 4096, seL4_PageBits,
   seL4_AllRights, 1, &child_addr)`;
2. `vspace_map_pages_at_vaddr(&helper.process.vspace, &frame_cap, NULL,
   child_addr, 1, seL4_PageBits, reservation)` (ejemplo de reserva + mapeo en
   `src/tests/vspace.c:279-289`);
3. pasar `child_addr` al hijo igual que ahora.

## Integración a la suite

1. Copiar `shm_test.c` a
   `projects/sel4test/apps/sel4test-tests/src/tests/shm_test.c`.
2. El `CMakeLists.txt` de la app usa `file(GLOB ... src/tests/*.c ...)`
   (`apps/sel4test-tests/CMakeLists.txt:18-26`), así que no hay que editar
   listas a mano; sí hay que re-ejecutar CMake para que el glob vea el archivo
   nuevo.
3. Recompilar `sel4test-tests` y correr el suite. El test aparece como
   `LSHM0001`.

No requiere cambios de Kconfig ni de configuración del kernel.

## Validación realizada

No se compiló nada dentro de `<sel4test-tree>` (sólo se leyeron sus
headers y flags). Se copiaron `helpers.h` y `test.h` a un staging en
`<work>/shm-syntaxcheck/` junto con `shm_test.c` en una estructura
`src/tests/`, y se usaron exactamente los `FLAGS` e `INCLUDES` del build real
(extraídos de `build/build.ninja` para `linux_personality.c.obj`).

Configuración del build existente: `x86_64`, `pc99`, `Debug`, `KERNEL_MCS=OFF`.

Resultados:

```
gcc -fsyntax-only <FLAGS> <INCLUDES> src/tests/shm_test.c   -> OK
gcc -c            <FLAGS> <INCLUDES> src/tests/shm_test.c   -> OK (shm_test.o)
```

Los headers generados del build funcionaron correctamente; no hubo fallas por
headers faltantes.

## Riesgos y limitaciones

- **Sólo x86_64 fue compilado.** Todo lo que usa el test es API portable
  (`vspace_share_mem`, `create_helper_process`), pero ARM/AArch64 no se validó.
- **Fuga intencional de recursos**: `VSPACE_PRESERVE` deja el frame y el cap
  duplicado sin liberar. Es consistente con el resto del suite, que usa
  allocaciones *leaky* y corre una sola vez por boot. Para liberarlo habría
  que hacer `vspace_get_cap(&helper.process.vspace, child_addr)` antes de
  `cleanup_helper()`, y después `vka_cnode_delete()` + `vka_cspace_free()`
  sobre ese slot, y recién entonces desmapear el padre con `VSPACE_FREE`. No se
  implementó para no agregar riesgo.
- **Depende del clonado de ELF**: el hijo ejecuta `shm_child_writer`, que vive
  en las regiones ELF clonadas por `helpers.c:212-216` en las mismas direcciones
  virtuales. Es el mismo mecanismo que usa `LPROC0001`
  (`linux_personality.c:199-210`).
- **Comunicación de datos**: sólo se pasan palabras por `start_helper`
  (`helpers.c:281-283`); nunca punteros a datos del padre. El VA del hijo es un
  número y se serializa como decimal
  (`sel4utils_create_word_args`, `libsel4utils/src/process.c:88-101`).
- **Orden de memoria**: la sincronización es secuencial (el padre arranca al
  hijo, el hijo termina con IPC, el padre espera). `volatile` evita que el
  compilador optimice accesos, y la IPC de finalización actúa como punto de
  sincronización. No es un test de memoria débil ni multicore.
- **Atributos de cache**: ambos mapeos son cacheable (`cacheable = 1`,
  `seL4_AllRights`), condición necesaria para que dos mapeos del mismo frame
  sean coherentes.
- `_Static_assert` requiere C11; el build usa `-std=gnu11`.
- Si `vspace_share_mem` devolviera `NULL` en runtime, `test_assert` falla el
  test y no se limpia el helper (estilo habitual de este suite).

## Confianza

- **Compilación: alta.** Verificada con los flags e includes reales del build
  (`-fsyntax-only` y `-c`).
- **Ejecución: media-alta.** El camino `create_helper_process` +
  `start_helper` ya lo usa `LPROC0001`, y `vspace_share_mem` ya se usa en
  `serial_server.c`. La parte no ejercitada es compartir un frame entre el
  proceso de test y un helper y verificarlo con patrón/checksum. No se corrió
  en QEMU ni en hardware.
