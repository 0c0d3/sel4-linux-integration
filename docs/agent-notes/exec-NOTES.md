# exec real de un ELF en un proceso nuevo

Módulo que carga y ejecuta un binario ELF distinto (no una copia del
proceso actual) dentro de un proceso seL4 nuevo, con CSpace y VSpace
propios, y verifica el "exit code" que devuelve.

Salida de esta tarea:

- `exec_test.c`   – `DEFINE_TEST(EXEC0001, ...)` + fallback portable.
- `payload.S`     – ELF mínimo y autocontenido que ejecuta el hijo (x86-64).
- `build_payload.sh` – compila `payload.S` y genera `exec_payload.h`.
- `exec_payload.h` – ELF embebido como array de bytes (generado y versionado).

---------------------------------------------------------------------
## 1. Cómo funciona

1. Se crea un proceso helper con CSpace/VSpace **vacíos** (sin clonar la
   imagen actual), mismo recetario que `create_helper_process_custom_asid()`
   (`helpers.c:188-220`) pero con `process_config_create_vspace(config, NULL, 0)`.
2. Se copia un endpoint del padre al CSpace del hijo con
   `sel4utils_copy_path_to_process()`; el cptr resultante se parchea dentro
   de la imagen ELF embebida.
3. Se parchea también el valor de "exit code" dentro de la imagen.
4. `elf_newFile()` + `sel4utils_elf_load()` cargan el ELF en el VSpace del
   proceso nuevo. `sel4utils_elf_load()` devuelve el entry point del ELF.
5. `sel4utils_spawn_process()` arma stack/contexto inicial y arranca el TCB.
6. El payload ejecuta `seL4_Send(endpoint, msginfo(len=1))` con `MR0` =
   exit code (syscall directo, sin libc). El test padre hace
   `wait_for_helper()` (`helpers.c:357-363`), que recibe el mensaje y
   devuelve `MR0`; se compara con el valor esperado.
7. `cleanup_helper()` suspende el TCB y libera proceso/endpoint.

El payload no depende de libc ni de sel4runtime: es código máquina puro
(`payload.S`) que usa el ABI de syscalls de seL4 x86-64. El test comprueba
además que `entry == EXEC_PAYLOAD_ENTRY` (0x400000) y que el valor
recibido es el parcheado, lo que demuestra que se ejecutó la imagen ELF
cargada y no el binario actual.

---------------------------------------------------------------------
## 2. APIs y file:line relevantes

### Framework de tests

- `DEFINE_TEST` / sección `_test_case`:
  `seL4_libs/libsel4test/include/sel4test/test.h:143-153`.
  El driver descubre los tests leyendo la sección `_test_case`
  (`sel4test-driver/src/main.c:315`).
- `env_t`, `env->vka`, `env->vspace`, `env->asid_pool`, `env->endpoint`,
  `env->regions`: `libsel4test/include/sel4test/test.h:38-77`.
  En el proceso de tests `env->regions` viene de `init_data->elf_regions`
  (`sel4test-tests/src/main.c:211-212`).
- `TEST_PROCESS_CSPACE_SIZE_BITS` (17): `sel4test-driver/include/test_init_data.h:14`.

### Creación de procesos / ELF

- `sel4utils_configure_process_custom()`: `libsel4utils/src/process.c:478-677`.
  - lookup en CPIO si `config.is_elf`: `process.c:539-546`
    (`cpio_get_file(_cpio_archive, ...)`).
  - carga/reserva ELF y phdrs: `process.c:550-576`.
  - configuración de thread: `process.c:600-618`.
- `process_config_elf()`: `libsel4utils/include/sel4utils/process_config.h:82-89`.
- `process_config_noelf()`: `process_config.h:91-98`.
- `process_config_create_vspace()`: `process_config.h:123-131`.
- `process_config_fault_endpoint()`: `process_config.h:145-157`.
- `sel4utils_spawn_process()`: declaración `sel4utils/process.h:121-122`,
  implementación `libsel4utils/src/process.c:224-265`.
- `sel4utils_spawn_process_v()`: `sel4utils/process.h:144-145`,
  `process.c:267-372`.
- `sel4utils_elf_load()`: declaración `sel4utils/elf.h:81-83`,
  implementación `libsel4utils/src/elf.c:537-541`
  (wrapper de `sel4utils_elf_load_record_regions()`, `elf.c:473-510`).
- `sel4utils_elf_reserve()`: `sel4utils/elf.h:96-97`.
- `entry_point()` rechaza entry points de más de 32 bits:
  `libsel4utils/src/elf.c:444-454`. Por eso el payload se linkea en 0x400000.
- `elf_newFile()`: `util_libs/libelf/include/elf/elf.h:61`.

### Helpers reutilizados

- `create_helper_process_custom_asid()`: `sel4test-tests/src/helpers.c:188-220`.
- `start_helper()` (spawn de proceso): `helpers.c:264-313` (287-307).
- `wait_for_helper()`: `helpers.c:357-363`.
- `cleanup_helper()`: `helpers.c:315-332`.

### ABI del payload (x86-64)

- Registros del ABI de syscall: `kernel/libsel4/sel4_arch_include/x86_64/sel4/sel4_arch/syscalls_syscall.h:21-43`
  (`rdi`=cap, `rsi`=msginfo, `rdx`=nº syscall, `r10/r8/r9/r15`=MR0..MR3).
- Enum de registros: `kernel/include/arch/x86/arch/64/mode/machine/registerset.h:23-73`.
- `msgRegisters = { R10, R8, R9, R15 }`:
  `kernel/src/arch/x86/64/machine/registerset.c:12-14`.
- `seL4_SysSend = -3`: `build/libsel4/include/sel4/syscall.h:20`.

---------------------------------------------------------------------
## 3. Limitación exacta del framework

No es posible cargar un ELF arbitrario "por nombre" desde el proceso de
tests:

- `sel4test-tests` define el archivo CPIO como símbolos dummy:
  `projects/sel4test/apps/sel4test-tests/src/main.c:34-35`
  (`char _cpio_archive[1]; char _cpio_archive_end[1];`).
- Por eso `sel4utils_configure_process()` / `process_config_elf()` no
  encuentran ninguna imagen: `libsel4utils/src/process.c:539-546`
  termina en `"does not exist in CPIO"`.
- El proceso de tests sólo conoce su propia imagen, descripta por
  `env->regions` (`main.c:211-212`), y el driver fue quien leyó el CPIO
  (`sel4test-driver/src/main.c:409-414`, `459-465`). El hijo no hereda ese
  archivo ni un cap al mismo.

Además:

- El loader de `sel4utils` no aplica relocaciones: asume ELF ejecutable
  con direcciones fijas (`sel4utils_elf_load()` reserva en las vaddr del
  ELF, `elf.c:473-510`), y rechaza entry points ≥ 2^32 (`elf.c:444-454`).
- El payload embebido es código x86-64: sólo válido para
  `CONFIG_ARCH_X86_64`. En otras arquitecturas el test degrada al fallback
  (proceso nuevo con la imagen actual y entry point distinto), que es lo
  más cercano sin archivo ELF.

---------------------------------------------------------------------
## 4. Integración

Para probarlo en el árbol hay que copiarlo (esto NO se hizo, por la regla
de no modificar el árbol compartido):

```
cp exec_test.c exec_payload.h \
   <sel4test>/apps/sel4test-tests/src/tests/
```

`CMakeLists.txt` de `sel4test-tests` hace `GLOB src/tests/*.c`, así que no
hace falta tocar CMake. `#include "../helpers.h"` resuelve porque el
archivo queda en `src/tests/`. Luego, rebuild normal del proyecto.

Regenerar el payload embebido (requiere toolchain host x86-64):

```
cd <build-work>/agents/exec
./build_payload.sh
```

---------------------------------------------------------------------
## 5. Verificación realizada

- Sí: compilación del módulo contra los headers/flags reales del build
  (x86-64, `-march=nehalem`, `-nostdinc`, Debug), con el objeto generado
  fuera del árbol compartido (`<build-work>/agents/exec/`).
  Resultado: compila sin errores ni warnings propios (con `-Wall -Wextra`
  los únicos warnings vienen de headers del framework, no de
  `exec_test.c`).
- Sí: inspección del ELF embebido (`readelf -l`, `objdump -d`), phdrs y
  offsets de parche correctos.
- No: ejecución en seL4/QEMU. Requeriría rebuild del driver + CPIO + imagen
  de boot dentro del árbol compartido, lo que está prohibido.

---------------------------------------------------------------------
## 6. Riesgos

- **Dirección de carga**: el payload se linkea en 0x400000. El VSpace hijo
  arranca su allocator en `last_allocated = 0x10000000`
  (`libsel4utils/src/vspace/bootstrap.c`, `common_init`), por lo que
  0x400000 queda libre; si una futura versión cambia esa política podría
  colisionar con stack/IPC buffer del thread.
- **Fault del hijo**: el fault endpoint es `env->endpoint` (igual que los
  helpers existentes). Un fallo del payload (instrucción inválida, cap
  erróneo) llega al driver como fault; el test puede abortarse en vez de
  fallar limpiamente.
- **Orden de cleanup**: `cleanup_helper()` libera el endpoint antes de
  destruir el CSpace del hijo (que todavía tiene una copia del cap). Es el
  comportamiento existente (`helpers.c:315-332`) y no se modificó.
- **ABI hardcodeado**: el payload depende de `seL4_SysSend = -3` y del
  mapeo de registros x86-64; un cambio de ABI en seL4 lo rompería.
- **Tamaño del stack del test**: el módulo es chico; no debería afectar
  `CONFIG_SEL4UTILS_STACK_SIZE`.

---------------------------------------------------------------------
## 7. Confianza

- **Compilación/integración de APIs: alta.** Verificada con los headers y
  flags exactos del árbol.
- **Funcionamiento en runtime: media.** El camino de carga de ELF es el
  mismo que usa el driver para cargar `sel4test-tests`, y el ABI del
  syscall está derivado del código de libsel4/kernel; pero no se ejecutó en
  QEMU, y quedan los riesgos de dirección/fault/cleanup de arriba.

---------------------------------------------------------------------
## 8. Problemas abiertos / mejoras

- Probar en QEMU pc99 integrando el test en un árbol de trabajo aparte
  (worktree/copia), no en el compartido.
- Hacer el fault endpoint propio del test y distinguir mensaje de fault
  vs. mensaje de exit para un fallo limpio.
- Si se quiere portar a ARM/RISC-V, escribir payload equivalente por
  arquitectura (el ELF es específico).
- Se podría extender el payload a varios pasos (varios mensajes, uso de
  memoria compartida) para un "exec" más rico.
