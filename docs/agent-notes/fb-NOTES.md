# Driver de framebuffer en userspace seL4 (x86_64 / QEMU pc99)

## 1. Entregables

| Archivo | Descripción |
|---|---|
| `fb_test.c` | Test `FB0001` con `DEFINE_TEST`: enumeración PCI de la VGA, lectura/decodificación de BAR0, intento de mapeo real del framebuffer, mapeo uncached verificable de fallback y sonda del frame de dispositivo disponible. |
| `NOTES.md` | Este documento. |
| `.syntax/` | Árbol mínimo de symlinks (solo para el chequeo de sintaxis con las rutas relativas reales `../helpers.h` y `test.h`). No forma parte del test. |

No se modificó nada en `<sel4test-tree>`. Todo el trabajo está en
`<build-work>/agents/fb/`.

## 2. Entorno

- Árbol precompilado de seL4test para x86_64, plataforma pc99, corriendo en QEMU.
- Configuración observada en `build.ninja`: `CONFIG_ARCH_X86` y
  `CONFIG_ARCH_X86_64`.
- QEMU `pc` con `-cpu Nehalem,... -smp 1 -m size=3G` (los argumentos exactos de
  `build/simulate`).
- Observación en runtime (monitor de QEMU, `info pci`, misma configuración de
  máquina que usa seL4test): la VGA es `1234:1111` (QEMU stdvga/bochs),
  `BAR0 = 0xFD000000` tamaño 16 MiB (`[0xfdffffff]`), `BAR2 = 0xFEBB0000`.
  Esto confirma que el firmware de la máquina asigna las BAR antes de
  arrancar el kernel y que `FB_NOMINAL_SIZE = 16 MiB` en `fb_test.c:92` es
  correcto para este entorno.

## 3. Diseño del test

Todo en `fb_test.c`:

1. `pci_get_ioport_cap()` (`fb_test.c:121`): obtiene la cap de I/O ports
   0xCF8-0xCFF. Usa el camino normal de `sel4test` y, si el framework solo
   autoriza COM1, el mismo RPC protobuf que usa `arch/x86/arch.c` (mismo
   mecanismo que `pci_personality.c:64-114`).
2. `pci_read_config32()` (`fb_test.c:177`): mecanismo #1 de config space con
   `seL4_X86_IOPort_Out32`/`In32` (equivalente a `pci_personality.c:120-145`).
3. `pci_find_display()` (`fb_test.c:229`): enumera bus 0, dev 0..31,
   func 0..7, y se queda con la primera función de base class 0x03 (display).
   Lee las 6 BAR.
4. `pci_bar_decode()` (`fb_test.c:288`): distingue I/O vs memoria, detecta BAR
   de 64 bits y extrae la dirección base (`raw & ~0xF`, más la palabra alta si
   corresponde). Es el "driver" de la BAR.
5. `fb_map_and_probe()` (`fb_test.c:381`): camino real del framebuffer:
   `vka_alloc_frame_at(&env->vka, PAGE_BITS_4K, BAR0, &frame)` +
   `vspace_map_pages(..., cacheable = 0)` + patrón de píxeles con
   restauración. Si el allocator algún día puede dar ese frame, este camino se
   activa solo.
6. `uncached_ram_pattern_test()` (`fb_test.c:421`): máximo verificable hoy.
   Asigna un frame de RAM normal, lo mapea **uncached** con
   `vspace_map_pages(..., cacheable = 0)`, escribe un patrón en la página
   completa, lo lee de vuelta, restaura el contenido original y verifica la
   restauración. Además imprime `vka_object_paddr()` (que da `VKA_NO_PADDR`)
   frente a `seL4_X86_Page_GetAddress()` (que sí da el paddr real): evidencia
   en runtime de la limitación del allocator.
7. `device_frame_probe()` (`fb_test.c:531`): el único frame de dispositivo
   real que el driver entrega al test es `env->device_frame`. Se obtiene su
   paddr con `seL4_X86_Page_GetAddress`, se mapea uncached, se imprime, y:
   - si cae dentro del rango del framebuffer y el mapeo es escribible, hace el
     patrón completo con restauración;
   - si no, hace una única lectura de 32 bits **solo** si el paddr está en una
     región MMIO conocida de pc99 (`paddr_read_is_safe()`, `fb_test.c:501`);
   - si el paddr es desconocido, no lo dereferencia.
8. `test_framebuffer()` (`fb_test.c:585`) y
   `DEFINE_TEST(FB0001, ...)` (`fb_test.c:633`).

## 4. Hallazgo principal: por qué no se puede mapear el framebuffer

No es un problema del test ni de la BAR: es una propiedad de cómo se reparten los
untyped en este árbol. Hay dos razones independientes:

### (a) Los untyped que recibe el test no llevan dirección física

`projects/sel4test/apps/sel4test-tests/src/main.c:103-112` agrega los untyped al
allocman del proceso de tests pasando `NULL` como paddr:

```c
allocman_utspace_add_uts(allocator, 1, &path, &size_bits, NULL,
                         ALLOCMAN_UT_KERNEL);
```

El propio comentario (`main.c:109-110`) dice que el paddr no se necesita. Como
consecuencia, `utspace/split.c:226-228` saltea todo nodo con
`ALLOCMAN_NO_PADDR` al buscar por dirección, y `split.c:254-267` termina en
"Failed to find any untyped capable of creating an object at address ...".
`vka_alloc_frame_at()` no puede funcionar, aunque el paddr de la BAR se conozca.

### (b) El untyped del framebuffer ni siquiera llega al test

`vka_alloc_untyped()` (`libsel4vka/include/vka/object.h:125-128`) usa
`vka_alloc_object()` (`object.h:88-91`), que llama a `utspace_alloc` con
`canBeDev = false` (`libsel4allocman/src/vka.c:112-115`). Con
`paddr = ALLOCMAN_NO_PADDR` y `canBeDev = false`, `split.c:283-294` solo busca en
los pools de RAM normal (`split->heads`), nunca en `dev_heads`/`dev_mem_heads`.

El untyped de dispositivo de la VGA queda en el driver, que sí tiene los paddr:
`sel4test-driver/src/main.c:424-444` lo usa para regalar un único frame de 4K
(`env->device_obj`) al proceso de tests
(`sel4test-driver/src/testtypes.c:236` copia los untyped ya asignados y
`testtypes.c:242-243` copia ese frame). `arch_init_allocator()` no agrega nada
en x86 (`sel4test-tests/src/arch/x86/arch.c:65-67`).

### Consecuencia

`vka_alloc_frame_at(BAR0)` falla en `fb_test.c:386`, y el test lo informa y
continúa. Si un futuro árbol pasa los untyped de dispositivo con su paddr al
proceso de tests, el camino de `fb_map_and_probe()` se activa sin cambiar el
test.

## 5. APIs usadas y mapeo uncached

- `vka_alloc_frame_at`, `vka_alloc_frame`, `vka_free_object`, `vka_object_paddr`
  (`libsel4vka/include/vka/object.h:88-91,125-128,200-205`).
- `vspace_map_pages`, `vspace_unmap_pages`, `VSPACE_FREE`/`VSPACE_PRESERVE`
  (`libsel4vspace/include/vspace/vspace.h:571-593,315-339`).
- `seL4_X86_Page_GetAddress` (`seL4_ARCH_Page_GetAddress`,
  `libsel4vspace/arch_include/x86/vspace/arch/page.h:25-26`).
- `seL4_X86_IOPort_Out32`/`In32`, `simple_get_IOPort_cap`, `sel4rpc_call`.
- `env->device_frame` (`libsel4test/include/sel4test/test.h:70`).

El atributo uncached sigue este camino exacto:
`vspace_map_pages(..., cacheable = 0)` →
`libsel4utils/src/mapping.c:31-32` usa `seL4_ARCH_Uncached_VMAttributes` →
`libsel4vspace/arch_include/x86/vspace/arch/page.h:34-37` lo define como
`seL4_X86_CacheDisabled` → `kernel/libsel4/arch_include/x86/sel4/arch/types.h:31-34`
lo fija en 2 (bit PCD).

No es posible leer de vuelta el bit PCD/PAT desde userspace en x86_64:
`seL4_X86_PageDirectory_GetStatusBits` tiene condición `CONFIG_ARCH_IA32`
(`kernel/libsel4/arch_include/x86/interfaces/object-api-arch.xml:100-110`).
Por eso "verificar atributos" significa acá: ejercitar el camino real con
`cacheable = 0` y verificar que el mapeo resultante funciona (escritura y
lectura coherentes), no leer el bit desde userspace.

## 6. Integración

- Copiar `fb_test.c` a
  `projects/sel4test/apps/sel4test-tests/src/tests/`. El `CMakeLists.txt` de
  `sel4test-tests` usa `file(GLOB ... src/tests/*.c ...)`
  (`projects/sel4test/apps/sel4test-tests/CMakeLists.txt:18-27`), así que no hay
  que editar el build. Re-ejecutar cmake/ninja.
- El test usa `#include "../helpers.h"`, `DEFINE_TEST` y las macros
  `test_assert`/`test_check`/`test_eq`/`sel4test_get_result`, igual que el resto
  de los tests del directorio.
- Requiere `CONFIG_ARCH_X86` (todo el cuerpo está bajo ese `#ifdef`) y una VGA
  presente (QEMU por defecto la tiene, incluso con `-nographic`).
- ID de test: `FB0001`.

## 7. Riesgos

- **Camino real del framebuffer**: si se habilita, escribe 16 palabras (64 B) y
  las restaura. Si el hardware no devuelve exactamente lo escrito (bits
  reservados/alpha), la verificación fallaría. Hoy ese camino no se ejecuta.
- **`device_frame_probe`**: el paddr es desconocido hasta runtime. Fuera del
  framebuffer solo se hace una lectura de 32 bits y solo en regiones MMIO de
  pc99 listadas en `paddr_read_is_safe()`. Ningún write fuera del framebuffer.
  El peor caso es un paddr no listado: se mapea pero no se dereferencia.
- **Tamaño de BAR**: no se escribe la BAR para medir su tamaño (podría ser
  riesgoso en hardware desconocido). Se asume 16 MiB, que coincide con QEMU
  stdvga; si la BAR fuera mayor, la detección de "device_frame dentro del
  framebuffer" podría no dispararse (solo afecta la sonda opcional).
- **`test_check(vga.found)`**: con `-vga none` el test fallaría a propósito. Es
  un requerimiento explícito del test, no un flakiness.
- **Dependencia del RPC de IOPort**: el fallback para 0xCF8 depende de que el
  driver tenga la cap de `IOPortControl`; ya está probado por
  `pci_personality.c` en este árbol.

## 8. Confianza

| Aspecto | Confianza |
|---|---|
| Enumeración PCI y lectura/decodificación de BAR0 | Alta |
| Imposibilidad de mapear el framebuffer en este entorno (dos razones independientes) | Alta |
| Mapeo uncached del frame de RAM y patrón/restauración | Alta (mismo camino que `dma_personality.c`) |
| Sonda de `env->device_frame` | Media (su paddr solo se conoce en runtime; la lectura está acotada) |
| Que el test completo pase en QEMU pc99 | Alta, con la salvedad de que no se pudo ejecutar aquí (ver abajo) |

## 9. Problemas abiertos

- **No se ejecutó el test**: hubiera requerido modificar el árbol de `work` o
  integrarlo, y eso está prohibido. La verificación fue de sintaxis y revisión
  estática.
- No se puede leer el atributo de cacheo desde userspace en x86_64 (ver §5).
- El camino de mapeo del framebuffer real no está probado en runtime.
- `vspace_personality.c` no existe en el árbol; se usaron
  `src/tests/vspace.c` (patrón reserva + `vspace_map_pages_at_vaddr`,
  `vspace.c:279-288`) y `libsel4utils/src/mapping.c`.
- `dma_personality.c:68-86` documenta la misma limitación de paddr en este
  árbol; este trabajo la confirma para el framebuffer y agrega la segunda razón
  (los untyped de dispositivo no llegan al test).

## 10. Verificación de sintaxis

Se usaron los `FLAGS` e `INCLUDES` reales de la regla de
`pci_personality.c.obj` en `build/build.ninja`:

```
gcc --sysroot=<sel4test-tree>/build \
    $INCLUDES $FLAGS -fsyntax-only \
    <build-work>/agents/fb/.syntax/src/tests/fb_test.c
```

Resultado: **sin errores**. Con `-Wall -Wextra` el único warning es el cast
habitual de `DEFINE_TEST` (`test.h:148`), que aparece igual en todos los tests
del árbol.
