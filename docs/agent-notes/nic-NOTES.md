# Notas: probe de NIC en userspace seL4 (x86_64 / QEMU pc99)

Alcance: investigación y test hechos leyendo el árbol compilado de seL4test en
`<sel4test-tree>` (sin modificarlo nunca). Entregables en
`<build-work>/agents/nic/`:

- `nic_test.c`  - test con `DEFINE_TEST` que detecta la NIC, mapea su BAR MMIO
  uncached y valida la MAC.
- `NOTES.md`    - este documento.
- `check-syntax.sh` - verificación de sintaxis con los FLAGS/INCLUDES reales.
- `run*.log`    - evidencia de las corridas en QEMU (ver §8).

Todas las referencias `archivo:línea` son relativas a `<sel4test-tree>/`
salvo las de nuestros propios archivos/logs.

## 1. Plataforma

- x86_64, pc99, sin IOMMU, sin MCS: `build/kernel/gen_config/kernel/gen_config.h`.
- QEMU del entorno (`qemu-system-x86_64 8.2.2`) expone por defecto una
  e1000 en 00:03.0 (`8086:100e`), BAR0 MMIO `0xfeb80000` (128 KiB) y BAR1
  I/O `0xc000-0xc03f`. Confirmado en la corrida: `run.log:228-233` y con
  `info pci` de QEMU.
- La MAC por defecto de QEMU es `52:54:00:12:34:56` (RAL0=0x12005452,
  RAH0=0x80005634 con AV=1): `run.log:232-233`.

## 2. Enumeración PCI (patrón de `pci_personality.c`)

Mecanismo #1: `CONFIG_ADDRESS=0xCF8`, `CONFIG_DATA=0xCFC`.
Dirección = `0x80000000 | bus<<16 | dev<<11 | func<<8 | (offset & 0xFC)`.

- Lectura de 32 bits: `seL4_X86_IOPort_Out32` + `seL4_X86_IOPort_In32`
  (`projects/sel4test/apps/sel4test-tests/src/tests/pci_personality.c:120-145`).
- La cap de I/O port se pide con `simple_get_IOPort_cap`; como el framework
  solo autoriza COM1 (`projects/sel4test/apps/sel4test-tests/src/arch/x86/arch.c:18-42`),
  se cae al mismo RPC protobuf que usa arch.c pero con 0xCF8-0xCFF
  (`pci_personality.c:64-114`). Nuestro test reusa exactamente ese fallback.
- Offsets del header: 0x00 vendor/device, 0x04 command/status, 0x08
  class/subclass/prog-if, 0x10-0x24 BARs, 0x34 cap pointer.
- El test recorre bus 0, dev 0-31, func 0-7. Las funciones inexistentes
  devuelven `0xFFFF` en vendor y se descartan.

## 3. Cómo se obtiene el frame del BAR (hallazgo clave)

El proceso de test **no** recibe los untypeds de dispositivo. El driver le
pasa solo untyped de memoria normal (`projects/sel4test/apps/sel4test-driver/src/testtypes.c:47-63,236`;
en el proceso de test se registran sin paddr en
`projects/sel4test/apps/sel4test-tests/src/main.c:83-119`). Tampoco alcanza
`env->device_frame` (`projects/seL4_libs/libsel4test/include/sel4test/test.h:70`,
cargado en `.../sel4test-tests/src/main.c:216`): es un único frame de
dispositivo arbitrario, no necesariamente el BAR de la NIC.

Pero el driver **sí** tiene todos los untypeds de dispositivo en su VKA:
`bootstrap_use_current_simple` los agrega como `ALLOCMAN_UT_DEV`
(`projects/seL4_libs/libsel4allocman/src/bootstrap.c:249-259,718-725`) y
`vka_utspace_alloc_at` los busca con `canBeDev=true`
(`.../libsel4allocman/src/vka.c:128-143`,
`.../libsel4allocman/src/utspace/split.c:252-268`).

Y el servidor RPC de sel4test expone `MemoryAllocMessage`:
`RpcMessage_memory_tag` con `address`, `size_bits`, `type`, `action`
(`projects/sel4_projects_libs/libsel4rpc/rpc.proto:15-20,74-80`), que el
driver atiende con `vka_utspace_alloc_at` sobre su VKA y devuelve la cap del
objeto en la respuesta (`.../libsel4rpc/src/server.c:21-56`). El cliente RPC
ya está disponible en `env->rpc_client`
(`projects/sel4test/apps/sel4test-tests/src/main.c:225`).

Por eso `nic_test.c` hace:

```c
RpcMessage rpcMsg = {
    .which_msg = RpcMessage_memory_tag,
    .msg.memory = {
        .address   = pagina_del_registro,   /* paddr 4K-alineada */
        .size_bits = PAGE_BITS_4K,
        .type      = kobject_get_type(KOBJECT_FRAME, PAGE_BITS_4K),
        .action    = Action_ALLOCATE,
    },
};
sel4rpc_call(&env->rpc_client, &rpcMsg, path.root, path.capPtr, path.capDepth);
```

Es el mismo mecanismo que usa el árbol en ARM para el frame de la consola
serial (`projects/sel4test/apps/sel4test-tests/src/arch/arm/arch.c:24-57`).

El kernel solo permite retipar frames desde un untyped de dispositivo
(`kernel/src/object/untyped.c:214-231`), que es justo lo que pedimos
(`seL4_X86_4K`).

## 4. Mapeo MMIO uncached

- `vspace_reserve_range(..., cacheable=0)` y `vspace_map_pages_at_vaddr`
  (patrón de `projects/sel4test/apps/sel4test-tests/src/tests/dma_personality.c:296-378`
  y `.../tests/vspace.c:279-288`).
- `cacheable=0` termina en `seL4_ARCH_Uncached_VMAttributes`, que en x86 es
  `seL4_X86_CacheDisabled`
  (`projects/seL4_libs/libsel4utils/src/mapping.c:18-48` (31-32),
  `projects/seL4_libs/libsel4vspace/arch_include/x86/vspace/arch/page.h:34-37`).
- El paddr de cada frame se puede consultar con
  `seL4_ARCH_Page_GetAddress` (`.../vspace/arch/page.h:25-26`;
  kernel: `src/arch/x86/kernel/vspace.c:18-35,1103`).
- El kernel solo prohíbe frames de dispositivo como IPC buffer
  (`kernel/src/arch/x86/kernel/vspace.c:651-671`); mapearlos en un VSpace
  normal es válido.

## 5. MAC

### e1000

- Registros: RAL0 `0x5400`, RAH0 `0x5404` (RAH bit 31 = address valid).
  Referencias en el driver del árbol:
  `projects/util_libs/libethdrivers/src/plat/pc99/intel.c:44-47` y lectura
  en `:580-593`; EEPROM por EERD en `:534-540`.
- El test pide la página que contiene RAL0 (`BAR0 + 0x5000` para el 82540EM) y
  lee el offset `0x400`. No escribe ningún registro (no reset, no init).
- MAC = RAL[0..3] + RAH[0..1] (los 6 bytes bajos).

### virtio-net

- Legacy (`1AF4:1000`): BAR0 I/O, device config en offset 0x14; MAC de 6
  bytes leída con `seL4_X86_IOPort_In32/In16` sobre una cap de I/O port de ese
  BAR (mismo RPC de ioport).
- Moderno (`1AF4:1041`): se recorre la lista de capacidades PCI y se busca
  `VIRTIO_PCI_CAP_DEVICE_CFG` (cfg_type=4). Layout del cap en
  `kernel`/virtio spec: `cap_vndr(0) cap_next(1) cap_len(2) cfg_type(3)
  bar(4) padding(5-7) offset(8-11) length(12-15)`. La MAC está al inicio del
  device config. Luego se pide/mapea la página del BAR correspondiente.

### Validación

`mac_is_valid()` exige que la MAC no sea todos ceros ni todos `FF`. Además se
imprime `AV` de RAH y se loguea explícitamente cuando alguna de las dos
condiciones falla.

## 6. Ausencia de NIC

Si la enumeración no encuentra ningún dispositivo class 0x02, el test imprime
`ausencia documentada` y registra `test_check(nic_count == 0)`: pasa sin
probar MMIO/MAC. Verificado con `-nic none` (`run-nonic.log:220-226`).

## 7. Integración

1. Copiar `nic_test.c` a
   `projects/sel4test/apps/sel4test-tests/src/tests/nic_personality.c`.
2. No hace falta tocar CMake: el `CMakeLists.txt` hace glob de
   `src/tests/*.c` (`projects/sel4test/apps/sel4test-tests/CMakeLists.txt:17-28`)
   y ya linkea `sel4rpc`, `sel4vka`, `sel4utils`, etc. (`:42-58`).
3. Reconfigurar y reconstruir el build (`griddle`/`ninja` o `init-build.sh`).
4. El test solo define `NIC0001` bajo `CONFIG_ARCH_X86` (igual que
   `pci_personality.c:25,235`).

## 8. Verificación realizada

### Sintaxis

`./check-syntax.sh`: `gcc -fsyntax-only` con los `FLAGS`/`INCLUDES` reales del
target `sel4test-tests` tomados de `build/build.ninja` (entrada de
`pci_personality.c.obj`), agregando `-I .../src/tests` para que resuelva
`#include "../helpers.h"`. Resultado: **OK**.

### Ejecución en QEMU

Para no modificar `work`, se copió el árbol completo a
`agents/nic/work` (luego borrado), se agregó el test como
`src/tests/nic_personality.c`, se configuró con
`griddle --PLATFORM=x86_64 --SIMULATION=ON --LibSel4TestPrinterRegex=NIC0001`
y se corrió `./simulate` con la misma QEMU del árbol. Cuatro configuraciones:

| NIC de QEMU | Resultado | Evidencia |
|---|---|---|
| e1000 (default) | **PASS**: BAR0 MMIO mapeado uncached, MAC 52:54:00:12:34:56 | `run.log:226-236` |
| ninguna (`-nic none`) | **PASS**: ausencia documentada | `run-nonic.log:220-226` |
| virtio-net-pci (legacy) | **PASS**: MAC por BAR0 I/O + 0x14 | `run-virtio-legacy.log:226-233` |
| virtio-net-pci-non-transitional | **PASS**: cap DEVICE_CFG en BAR4+0x2000, MAC MMIO | `run-virtio-modern.log:226-239` |

En las cuatro, la suite terminó con `Test suite passed. 3 tests passed.`
(el timeout posterior es esperado: la tarea raíz queda suspendida y QEMU no
sale solo).

Detalle del mapeo e1000 en la corrida real (`run.log:230-233`):

```
NIC: e1000 BAR0=0xfeb80000 (32-bit, mem enable, cmd=0x0103)
NIC: MMIO paddr=0xfeb85000 mapeado uncached en 0x10fb3000
NIC: e1000 RAL0=0x12005452 RAH0=0x80005634 AV=1
NIC: MAC (e1000 RAL/RAH) = 52:54:00:12:34:56
```

Notas de reproducción: en la copia hicieron falta dos ajustes del host, no
del deliverable: `xmllint` no está instalado (se reemplazó su script por un
no-op en la copia) y `protoc` se resolvió agregando
`<build-work>/protoc/bin` al `PATH`.

## 9. Riesgos / problemas abiertos

1. **El RPC de memoria no valida el paddr pedido** (`.../libsel4rpc/src/server.c:21-56`):
   cualquier cliente del driver puede pedir MMIO de cualquier dispositivo.
   En sel4test es aceptable (proceso de test confiable), pero para un driver
   de producción hace falta un servidor de recursos con política (por
   ejemplo, solo BARs asignados al cliente). Es el punto de diseño más
   importante que queda abierto.
2. **Fuga del untyped de dispositivo**: el frame asignado por el driver queda
   marcado como usado. `MemoryAllocMessage` con `action=FREE` usa el campo
   `address` como cookie del allocator (`server.c:50-54`), no como paddr; no se
   llama para no arriesgar corrupción del allocator. Fuga: 4 KiB por corrida.
3. Si el firmware no asigna BAR0 o deja memory space deshabilitado, el test
   falla explícitamente (`test_check(false)`), que es lo deseable.
4. No se hace sizing de BARs (evita escribir config space): se asume que
   RAL/RAH caen dentro de BAR0. Cierto para 82540EM (BAR de 128 KiB); para un
   dispositivo con BAR más chico la lectura podría traer basura (la MAC
   todo-FF se detectaría).
5. Solo bus 0 y no se usa el bit multifunción del header type: se recorren las
   8 funciones igual (mismo criterio que `pci_personality.c`).
6. Variantes de hardware: probado solo con los modelos de QEMU (82540EM,
   virtio legacy y moderno). Un e1000/e1000e físico puede tener otros BARs o
   requerir reset/init antes de leer una MAC válida.
7. Virtio legacy asume config en 0x14 con MSI-X deshabilitado; virtio moderno
   asume que la lista de caps es válida y que DEVICE_CFG está dentro de un BAR
   MMIO.
8. Es un probe de solo lectura: no hay reset, interrupciones ni DMA; no es un
   driver funcional todavía.
9. El mapeo uncached depende de `vspace_reserve_range(..., cacheable=0)`;
   si eso cambiara, MMIO quedaría cacheado y las lecturas serían incorrectas.
10. Solo x86 (`CONFIG_ARCH_X86`); en otras arquitecturas no define el test.

## 10. Confianza

- **Sintaxis/compilación con flags reales: alta** (verificado con el comando
  exacto del build).
- **Ejecución en QEMU (e1000, ausencia, virtio legacy y moderno): alta**
  (4 configuraciones pasaron end-to-end, incluido el mapeo MMIO uncached y la
  lectura de MAC).
- **Mecanismo RPC frame-de-dispositivo: alta** en este árbol (validado en
  runtime y respaldado por el uso equivalente en ARM).
- **Otras variantes de hardware / otros BARs: media** (no probado).
- **Modelo de seguridad del RPC para producción: baja**; requiere el servidor
  de recursos con política mencionado en §9.1.
