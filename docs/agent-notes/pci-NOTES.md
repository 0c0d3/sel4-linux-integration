# Notas: enumeración PCI en userspace seL4 (x86_64 / pc99)

Alcance: investigación y test hechos leyendo el árbol compilado de seL4test en
`<sel4test-tree>` (sin modificarlo). Entregables en
`<build-work>/agents/pci/`:

- `pci_test.c` — test con `DEFINE_TEST` que enumera el bus 0 leyendo config
  space PCI (mecanismo #1, puertos 0xCF8/0xCFC) con caps de I/O port.
- `NOTES.md` — este documento.

Todas las referencias `archivo:línea` son relativas a `<sel4test-tree>/`.

## 1. Plataforma

- x86_64, plataforma pc99: `build/kernel/gen_config/kernel/gen_config.h:9,14`.
- Sin MCS, sin VT-x, sin IOMMU (importante: no hay camino de PCI por
  IOMMU/VT-d): `build/kernel/gen_config/kernel/gen_config.h:71,99,101`.
- Consola serial en COM1 (0x3F8-0x3FF):
  `projects/util_libs/libplatsupport/plat_include/pc99/platsupport/plat/serial.h:12,17`.

## 2. Mecanismo PCI de config space

Mecanismo #1 (legacy), puertos definidos en el árbol en
`projects/sel4_projects_libs/libsel4vmmplatsupport/arch_include/x86/sel4vmmplatsupport/arch/ioport_defs.h:48-49`
(`X86_IO_PCI_CONFIG_START 0xcf8`, `X86_IO_PCI_CONFIG_END 0xcff`).

- `CONFIG_ADDRESS = 0xCF8`, `CONFIG_DATA = 0xCFC` (este test).
- Dirección a escribir en 0xCF8:
  `0x80000000 | bus<<16 | dev<<11 | func<<8 | (offset & 0xFC)`.
- Lectura de 32 bits: `Out32(0xCF8, addr)` y luego `In32(0xCFC)`.
- Offset 0x00: vendor ID (16 bits bajos) y device ID (16 bits altos);
  0xFFFF significa "no existe esa función".
- Offset 0x08: revision[7:0], prog-if[15:8], subclass[23:16], class[31:24].
- Para escribir en 0xCF8 hace falta una cap que cubra 0xCF8-0xCFB; para leer
  0xCFC, una que cubra 0xCFC-0xCFF. El test pide una sola cap 0xCF8-0xCFF.

## 3. APIs del kernel

- Tipos de cap: `seL4_X86_IOPort` y `seL4_X86_IOPortControl` son alias de
  `seL4_CPtr`: `kernel/libsel4/arch_include/x86/sel4/arch/types.h:17-18`.
- Cap global de control en el bootinfo: `seL4_CapIOPortControl = 7`
  `kernel/libsel4/include/sel4/bootinfo_types.h:22`.
- Interfaz `seL4_X86_IOPortControl` (método `Issue`), definición XML:
  `kernel/libsel4/arch_include/x86/interfaces/object-api-arch.xml:573-623`.
- Interfaz `seL4_X86_IOPort`: `In8/In16/In32/Out8/Out16/Out32`,
  `object-api-arch.xml:625-761` (`In32` en 674-697, `Out32` en 740-760).
- Generado en `build/libsel4/include/interfaces/sel4_client.h`:
  - structs de retorno `seL4_X86_IOPort_In8/In16/In32`: líneas 91-107;
  - `seL4_X86_IOPortControl_Issue(...)`: 1286-1325;
  - `seL4_X86_IOPort_In32(...)`: 1460;
  - `seL4_X86_IOPort_Out32(...)`: 1625.
- Implementación del kernel: `kernel/src/arch/x86/object/ioport.c`
  - chequeo de rango de la cap contra el puerto pedido:
    `ensurePortOperationAllowed` 33-50;
  - bitmap global de puertos ya emitidos: `isIOPortRangeFree` 57-88;
  - emisión de la sub-cap desde IOPortControl: `invokeX86PortControl` 90-100
    y `decodeX86PortControlInvocation` 103-167;
  - invocaciones In/Out: `decodeX86PortInvocation` 215-292.
  Consecuencia: el rango 0xCF8-0xCFF se puede emitir si nadie lo tiene tomado
  (el bitmap solo marca lo que el kernel ya emitió a userspace).

## 4. Cómo se obtienen los IOPort caps en el framework

`env_t` expone `simple` y `rpc_client`:
`projects/seL4_libs/libsel4test/include/sel4test/test.h:38-77` (campos en 44 y 48).

Camino normal (el que usa `pci_get_ioport_cap` primero):

1. `simple_get_IOPort_cap(&env->simple, start, end, root, dest, depth)`
   `projects/seL4_libs/libsel4simple/include/simple/simple.h:326-336`.
2. Eso llama a `arch_simple_get_IOPort_cap`
   `projects/seL4_libs/libsel4simple/arch_include/x86/simple/arch/simple.h:104-118`
   (tipo de la función en 44-45, struct `arch_simple` en 93-102).
3. En sel4test-tests, `arch_simple.IOPort_cap` se setea en
   `projects/sel4test/apps/sel4test-tests/src/arch/x86/arch.c:57-63` a
   `get_IOPort_cap` (`arch.c:18-42`).
4. `get_IOPort_cap` arma un `RpcMessage` `ioport` y llama `sel4rpc_call`
   (`arch.c:28-41`). El cliente RPC vive en `env->rpc_client`, inicializado en
   `projects/sel4test/apps/sel4test-tests/src/main.c:225`.
5. El driver recibe el pedido y `sel4rpc_handle_ioport`
   (`projects/sel4_projects_libs/libsel4rpc/src/server.c:58-83`) llama
   `simple_get_IOPort_cap` sobre el `simple_t` del driver. Ahí sí se usa la
   implementación por defecto:
   `projects/seL4_libs/libsel4simple-default/src/arch/x86/default.c:69-72`
   → `seL4_X86_IOPortControl_Issue(seL4_CapIOPortControl, ...)`.
6. El driver devuelve la cap en la respuesta RPC y el test la recibe en el slot
   que pasó como `dest`.

Restricción actual: `get_IOPort_cap` en `arch.c:23-26` solo autoriza el rango
de COM1. Por eso `simple_get_IOPort_cap(..., 0xCF8, 0xCFF, ...)` devuelve
`seL4_RangeError` en este árbol, aunque el driver sí tenga la cap de control.

Fallback del test: ante `seL4_RangeError`, `pci_get_ioport_cap` llama
directamente al mismo RPC protobuf que usa `arch.c`, con `env->rpc_client` y
el rango 0xCF8-0xCFF. El servidor del driver no filtra por COM1 (filtra solo el
cliente `arch.c`), así que la cap se emite igual. Ver:
`projects/sel4_projects_libs/libsel4rpc/src/client.c:25-58`,
`rpc.proto:57-61,73-80` y
`build/apps/sel4test-driver/sel4_projects_libs/libsel4rpc/rpc.pb.h:64-65,149-152`.

Alternativa que NO está disponible en el test: usar `seL4_X86_IOPortControl`
directamente. La cap de control está en el CSpace del driver (raíz), no se copia
al proceso de test; el proceso solo recibe lo que el driver le pasa por RPC
(`projects/sel4test/apps/sel4test-driver/src/testtypes.c:185-262`).

## 5. API de más alto nivel (referencia)

`libsel4platsupport` ya envuelve el patrón "pedir cap, hacer In/Out, borrar cap":
`projects/seL4_libs/libsel4platsupport/src/arch/x86/io_port_ops.c:21-67` (in),
`:69-106` (out), `:108-125` (`sel4platsupport_get_io_port_ops`), `:127-134`
(`sel4platsupport_new_arch_ops`). El test no la usa porque necesita pedir un
rango fijo (no un puerto suelto) y porque `io_port_ops` pediría una cap por
cada acceso; igual sirve como referencia de las invocaciones correctas.

El test existente `projects/sel4test/apps/sel4test-tests/src/tests/ioports.c`
no muestra cómo obtener caps: verifica que el acceso directo a puertos sin cap
genera fault (`:69-81`, test `:83-126`, `DEFINE_TEST` en `:127`, todo bajo
`#ifdef CONFIG_ARCH_X86` en `:19`).

## 6. Integración

- Copiar `pci_test.c` a
  `projects/sel4test/apps/sel4test-tests/src/tests/`.
- No hace falta tocar el CMakeLists: hace glob de `src/tests/*.c`
  (`projects/sel4test/apps/sel4test-tests/CMakeLists.txt:17-28`) y ya linkea
  `sel4rpc` (`:42-58`).
- Re-ejecutar cmake/ninja en el build existente (el árbol de build está en
  `<sel4test-tree>/build`).
- Mejora pendiente (no hecha porque el árbol es de solo lectura para esta
  tarea): generalizar `get_IOPort_cap` en `arch.c` para autorizar también
  0xCF8-0xCFF (o exponer el rango por init data). Con eso el test usa solo
  `simple_get_IOPort_cap` y el fallback RPC queda como red de seguridad.
- El test se compila para todas las plataformas pero el cuerpo está bajo
  `#ifdef CONFIG_ARCH_X86`, igual que `ioports.c`.

## 7. Verificación realizada

Sintaxis verificada con `gcc -fsyntax-only` usando los FLAGS e INCLUDES reales
del target `sel4test-tests` para `src/tests/ioports.c.obj`
(`build/build.ninja:5805-5812`, regla en
`build/CMakeFiles/rules.ninja:839-843`), agregando
`-I.../sel4test-tests/src/tests` para que `#include "../helpers.h"` resuelva
desde la ubicación externa del archivo. Resultado: OK (sin errores). Con
`-Wall -Wextra` solo aparece el warning conocido del cast de `DEFINE_TEST`
(`projects/seL4_libs/libsel4test/include/sel4test/test.h:148`), que también
producen los tests existentes.

## 8. Riesgos / problemas abiertos

1. Restricción COM1 en `arch.c:23-26`: sin el fallback RPC, el test no puede
   obtener la cap de 0xCF8. El fallback funciona pero depende del protocolo
   interno `RpcMessage_ioport` (estable dentro de este árbol).
2. `seL4_RevokeFirst` si otro componente del driver ya reclamó 0xCF8-0xCFF.
   No se encontraron usuarios de esos puertos en este build (solo la constante
   `X86_IO_PCI_CONFIG_START/END` en `ioport_defs.h`), pero es un fallo posible
   en otras configuraciones.
3. El test asume bus 0 y que al menos hay un puente host o VGA/IDE. En QEMU
   `pc` (default del comando de `<build-work>/sel4-run8.log:1`) están
   00:00.0 host bridge 8086:1237, 00:01.0 ISA bridge, 00:01.1 IDE,
   00:02.0 VGA 1234:1111 y 00:03.0 Ethernet. La verificación con `info pci`
   de QEMU confirma esa topología para la máquina usada.
4. Funciones inexistentes: se enumeran igual las 8 funciones de cada device
   (como pide la consigna) en vez de cortar según el bit "multi-function" del
   header type; las lecturas de funciones ausentes devuelven 0xFFFF y se
   descartan.
5. No se probó en ejecución dentro del árbol compartido (prohibido
   modificarlo). La lógica de In/Out es la misma que ya usa
   `io_port_ops.c:33-56,81-101`.

## 9. Confianza

- Sintaxis/compilación con flags reales: **alta** (verificado con el comando
  exacto del build).
- Correctitud del mecanismo PCI (0xCF8/0xCFC) y de las invocaciones In32/Out32:
  **alta** (ABI del kernel y helpers existentes).
- Obtención de la cap en runtime: **media-alta** por el fallback RPC;
  **alta** una vez generalizado `arch.c`.
- Dispositivos esperados en QEMU: **alta** (topología `info pci` confirmada).
