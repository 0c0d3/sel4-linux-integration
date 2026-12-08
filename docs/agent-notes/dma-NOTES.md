# DMA minimo en userspace seL4 (x86_64, SIN IOMMU)

Artefactos:

- `dma_test.c`: test `DEFINE_TEST(DMA0001, ...)` con un DMA manager minimo
  (`alloc(size) -> {vaddr, paddr}`, `free`), mapeo uncached, bounce buffer y
  casos de error.
- `check-syntax.sh`: extrae `FLAGS`/`INCLUDES` reales de
  `<sel4test-tree>/build/build.ninja` (regla de `src/tests/vspace.c`)
  y corre `gcc -fsyntax-only`. No modifica el arbol de trabajo.

Contexto verificado del build: `CONFIG_IOMMU` deshabilitado
(`<sel4test-tree>/build/kernel/gen_config/kernel/gen_config.h:101`),
plataforma pc99/x86_64.

---

## 1. APIs relevantes (file:line)

### Interfaz de DMA de las librerias

| Que | Donde |
|---|---|
| `ps_dma_man_t` (el "dma_manager" de libethdrivers) | `projects/util_libs/libplatsupport/include/platsupport/io.h:238-245` |
| `ps_dma_alloc/free/pin/unpin/cache_op` | `.../io.h:247-322` |
| `dma_alloc_pin()` (wrapper usado por drivers) | `projects/util_libs/libethdrivers/src/helpers.c:10-36` |
| `dma_unpin_free()` | `.../helpers.c:38-42` |
| Declaracion | `.../libethdrivers/include/ethdrivers/helpers.h:17-20` |
| Uso en drivers (buffers preasignados) | `.../libethdrivers/src/lwip.c:35,447`; `.../src/virtio_pci.c:145,154,397,401` |

### Implementaciones del manager en seL4

| Que | Donde |
|---|---|
| `sel4utils_new_page_dma_alloc()` (SIN IOMMU) | `projects/seL4_libs/libsel4utils/src/page_dma.c:186-201` |
| `dma_man_t` (vka + vspace) y metadata `dma_alloc_t` | `.../page_dma.c:19-28` |
| `dma_alloc()`: untyped contiguo | `.../page_dma.c:60-154` |
| Limite de alineacion 4K | `.../page_dma.c:68-71` |
| Redondeo a pagina y a potencia de 2 | `.../page_dma.c:72-80` |
| **Obtencion del paddr** | `.../page_dma.c:89` (`vka_utspace_paddr`) |
| Reserva del rango (cacheable como parametro) | `.../page_dma.c:112` |
| Mapeo con cookie de metadata | `.../page_dma.c:126` |
| Liberacion de la reserva | `.../page_dma.c:133` |
| `dma_pin()`: devuelve paddr | `.../page_dma.c:49-58` |
| `dma_free()` | `.../page_dma.c:30-47` |
| Operaciones de cache | `.../page_dma.c:160-184` |
| Variante con IOMMU | `projects/seL4_libs/libsel4utils/src/iommu_dma.c:10,190-205` |
| Con IOMMU `dma_pin()` devuelve el **vaddr** (IOVA) | `.../iommu_dma.c:170-173` |

### vspace / vka

| Que | Donde |
|---|---|
| `vspace_reserve_range(vspace, bytes, rights, cacheable, &vaddr)` | `projects/seL4_libs/libsel4vspace/include/vspace/vspace.h:100-101` |
| `vspace_map_pages_at_vaddr()` | `.../vspace.h:634-657` |
| `vspace_get_cookie()` | `.../vspace.h:877-895` |
| `map_pages_at_vaddr()` guarda `cookies[i]` | `projects/seL4_libs/libsel4utils/src/vspace/vspace.c:282-298` |
| `sel4utils_map_pages_at_vaddr()` | `.../vspace/vspace.c:338-361` |
| `sel4utils_get_cookie()` | `.../vspace/vspace.c:442-446` |
| `sel4utils_unmap_pages()` | `.../vspace/vspace.c:448-496` |
| `sel4utils_reserve_range_aligned()` | `.../vspace/vspace.c:572-601` |
| `sel4utils_free_reservation()` | `.../vspace/vspace.c:649-659` |
| `update_entries()` (cap+cookie) | `projects/seL4_libs/libsel4utils/include/sel4utils/vspace_internal.h:294-300` |
| `clear_entries_*` con `only_reserved` | `.../vspace_internal.h:138-152,315-328` |
| `vka_utspace_paddr_fn` | `projects/seL4_libs/libsel4vka/include/vka/vka.h:110` |
| `VKA_NO_PADDR` (= 1) | `.../vka.h:112` |
| `vka_utspace_paddr()` inline | `.../vka.h:290-304` |
| `vka_object_paddr()` | `.../vka/object.h:119-122` |
| `vka_alloc_untyped()` / `..._at()` | `.../object.h:125-134` |
| `vka_free_object()` | `.../object.h:102-117` |
| `vka_get_object_size()` | `.../object.h:293-321` |

### Atributos de mapeo

| Que | Donde |
|---|---|
| `cacheable ? Default : Uncached` al mapear | `projects/seL4_libs/libsel4utils/src/mapping.c:31-32` |
| `seL4_ARCH_Page_Map(...)` | `.../mapping.c:48` |
| `seL4_ARCH_Uncached_VMAttributes` en x86 = `seL4_X86_CacheDisabled` | `projects/seL4_libs/libsel4vspace/arch_include/x86/vspace/arch/page.h:37` |
| Valores x86 (`CacheDisabled = 2`, `Uncacheable = 3`, ...) | `kernel/libsel4/arch_include/x86/sel4/arch/types.h:30-38` |
| Documentacion `X86PageMap` / `X86PageGetAddress` | `kernel/libsel4/arch_include/x86/interfaces/object-api-arch.xml:275,405` |

### Kernel

| Que | Donde |
|---|---|
| `performPageGetAddress()` | `kernel/src/arch/x86/kernel/vspace.c:18-35` |
| Invocacion `X86PageGetAddress` | `.../vspace.c:1098-1104` |
| `getObjectSize()`: tipos arch ignoran `userObjSize` | `kernel/src/object/objecttype.c:34-37` |
| Retype secuencial desde `capFreeRef` | `kernel/src/object/untyped.c:182-190,223-231` |

### Referencias de test existentes

| Que | Donde |
|---|---|
| `DEFINE_TEST`, `test_assert`, `test_eq`, `test_error_eq` | `projects/seL4_libs/libsel4test/include/sel4test/test.h:107-155,217-224` |
| `env_t` / `struct env` | `.../test.h:38-77` |
| Ejemplo reserva + mapeo en vspace de test | `projects/sel4test/apps/sel4test-tests/src/tests/vspace.c:268-318` |
| Ejemplo cached vs uncached (ARM) | `.../src/tests/cache.c:36-66` |
| Flags reales de compilacion de tests | `<sel4test-tree>/build/build.ninja:6021-6036` |

---

## 2. Mecanismo para obtener el paddr (documentado y usado)

La cadena usada por el test es la misma de las librerias:

1. Se pide un **untyped** al VKA: `vka_alloc_untyped(vka, size_bits, &ut)`
   (`vka/object.h:125-128`). Un untyped es fisicamente contiguo y esta
   alineado a su tamano.
2. Se pide su direccion fisica:
   `paddr = vka_utspace_paddr(vka, ut.ut, seL4_UntypedObject, size_bits)`
   (`vka/vka.h:290-304`). Es exactamente lo que hace
   `page_dma.c:89`.
3. Se retipan frames de 4K del untyped:
   `seL4_Untyped_Retype(ut.cptr, kobject_get_type(KOBJECT_FRAME, 12), 12, ...)`.
   El kernel asigna desde `capFreeRef` en orden creciente y alineado
   (`untyped.c:182-190,223-231`), asi que el frame `i` queda en
   `paddr + i * 4096`.
4. Se reserva el rango en el vspace con `cacheable = 0`
   (`vspace_reserve_range`, `vspace.h:100-101`) y se mapea con
   `vspace_map_pages_at_vaddr(..., &cookie, ...)`, donde
   `cookie = (uintptr_t)alloc` (en `page_dma.c:126` se pasa
   `(uintptr_t *)&alloc`, que equivale al valor del puntero;
   `vspace/vspace.c:282-298` guarda `cookies[i]`).
5. `vspace_get_cookie()` (`vspace/vspace.c:442-446`) permite recuperar la
   metadata despues; es el mecanismo de `page_dma.c:49-58` para `dma_pin()`.

**Hallazgo importante en este arbol**: el proceso donde corren los tests
(`sel4test-tests`) registra los untypeds en allocman **sin paddr**:

```
allocman_utspace_add_uts(allocator, 1, &path, &size_bits, NULL, ALLOCMAN_UT_KERNEL);
```

`projects/sel4test/apps/sel4test-tests/src/main.c:103-116` (comentario:
"allocman doesn't require the paddr unless we need to ask for phys
addresses, which we don't"). `arch_init_allocator()` en x86 no agrega nada
(`.../src/arch/x86/arch.c:65-67`). Por eso alli `vka_utspace_paddr()` devuelve
`VKA_NO_PADDR` (= `ALLOCMAN_NO_PADDR` = 1): `vka.h:112` y
`libsel4allocman/include/allocman/utspace/utspace.h:39`.

Por eso el test usa dos mecanismos:

- **A (primario)**: `vka_utspace_paddr()` sobre el untyped (`page_dma.c:89`).
- **B (fallback)**: si A no esta disponible, retipar los frames y consultar
  el paddr real de cada uno con `seL4_ARCH_Page_GetAddress` (x86:
  `kernel/src/arch/x86/kernel/vspace.c:1098-1104`,
  `performPageGetAddress` en `:18-35`), exigiendo contiguridad
  (`frame_i == base + i*4K`) y usando `base`.

En ambos casos el test compara, pagina por pagina,
`GetAddress(frame_i).paddr` contra `buf.paddr + i*4096`; si el calculo via
untyped fuera incorrecto, el test falla.

**Por que no se usa GetAddress como mecanismo principal**: es solo de
consulta (no permite *asignar* memoria en un paddr elegido) y en la API
general depende de la arquitectura. Para DMA hay que asignar memoria contigua
y conocer su paddr; eso lo da el untyped del allocator. Si no hay paddr en el
allocator, la otra alternativa es mapear un frame de un untyped de paddr
conocido de antemano (`vka_alloc_untyped_at`, `object.h:130-134`), por ejemplo
un untyped de dispositivo provisto por la plataforma. Sin paddr conocido no
hay DMA seguro.

**Observacion**: `page_dma.c:105` pasa el `size_bits` del untyped a
`seL4_Untyped_Retype`; en la practica no es un problema porque para tipos de
arquitectura el kernel ignora `userObjSize` (`objecttype.c:34-37`). Nuestro
test pasa `PAGE_BITS_4K` explicitamente.

---

## 3. Riesgos de seguridad SIN IOMMU

Con `CONFIG_IOMMU` deshabilitado no hay aislamiento DMA: el dispositivo puede
escribir en **cualquier** direccion fisica. Un dispositivo malicioso o con
descriptores corruptos puede:

- escribir sobre el kernel, sobre otros procesos o sobre el propio proceso;
- leer memoria ajena (exfiltracion);
- escalar privilegios corrompiendo estructuras del kernel.

Un bounce buffer **no** impide que el dispositivo escriba donde quiera; solo
evita exponerle buffers del cliente y limita el dano si el dispositivo
respeta los descriptores que le damos. Las mitigaciones implementadas son:

1. **Bounce buffer** (`bounce_*`): el dispositivo solo DMA-ea sobre una
   region propia, alineada y acotada; el CPU copia de ida y vuelta.
2. **Validacion de rangos** (`dma_range_is_valid`): `(paddr, size)` debe estar
   contenido en una region registrada, `size > 0` y sin overflow
   (`paddr > UINTPTR_MAX - size`).
3. **Validacion de tamanos y punteros** en bounce y allocator (0, excesivo,
   alineacion invalida, doble free, puntero ajeno).
4. **Mapeo uncached**: evita incoherencias de cache CPU-DMA en x86.

Con IOMMU la historia cambia: el dispositivo ve solo IOVAs mapeadas
(`iommu_dma.c:170-173` devuelve el vaddr como IOVA) y el VT-d/SMMU aplica
permisos por dispositivo. Aun con IOMMU, un driver con un bug de validacion
puede mapear de mas; por eso la validacion de rangos sigue siendo necesaria.

Advertencia: en x86, mapear la misma memoria fisica como cached y uncached a
la vez puede producir aliasing de cache. Este test usa solo el mapeo uncached.

---

## 4. Que prueba `DMA0001`

1. `dma_manager_init()`.
2. Alloc de 2 paginas: vaddr/paddr no nulos, `size == 8K`, alineados a 4K,
   rango valido; casos invalidos: `size == 0`, `paddr + size` fuera de rango,
   `size == SIZE_MAX` (overflow). Se loguea si el paddr vino de
   `vka_utspace_paddr` o del fallback `Page_GetAddress`.
3. Cross-check de paddr contra `seL4_ARCH_Page_GetAddress` por frame.
4. Escritura/lectura de patrones byte y word sobre el mapeo uncached.
5. Segunda region: no solapamiento de vaddr ni de paddr.
6. Bounce buffer (`2` paginas): copia cliente->DMA, escritura simulada del
   dispositivo, copia DMA->cliente, y errores por tamano excesivo, `NULL`,
   tamano 0 y uso despues de destruir.
7. Errores del allocator: tamano 0, tamano excesivo, alineacion 8K y 12K,
   free de buffer ajeno, free de `NULL`.
8. Tamano no multiplo de pagina se redondea a 4K.
9. Free normal, doble free detectado, y reutilizacion del slot.

---

## 5. Integracion

El test esta pensado para `sel4test-tests`:

1. Copiar `dma_test.c` a
   `projects/sel4test/apps/sel4test-tests/src/tests/dma_test.c`.
2. Re-ejecutar cmake/ninja: el `CMakeLists.txt` usa
   `file(GLOB ... src/tests/*.c)`
   (`projects/sel4test/apps/sel4test-tests/CMakeLists.txt:18-27`), asi que no
   hace falta editar nada mas.
3. Corre en el entorno normal de tests (`env->vka`, `env->vspace`), sin
   privilegios extra.

No se modifico `<sel4test-tree>`: solo se leyo.

---

## 6. Verificacion y confianza

Verificado:

- Lectura de headers y fuentes para todas las APIs usadas.
- `gcc -fsyntax-only` con `FLAGS`/`INCLUDES` reales de `build.ninja`:
  **OK** (unico warning inicial de formato `%d` vs `size_t`, corregido).
- Compilacion a objeto (`-c`, salida en este directorio y luego borrada) con
  los mismos flags: **OK**.
- Con `-Wall -Wextra` solo aparecen warnings de headers existentes
  (`print_error_in_ipc` sin usar `e`, cast de `DEFINE_TEST`), no del codigo
  nuevo.

Confianza:

- **Alta** en que compila con el toolchain y flags del build actual.
- **Media-alta** en el comportamiento en runtime: no se pudo ejecutar porque
  el arbol de trabajo no se puede modificar y el test no esta en el build.
  Los puntos de mayor riesgo son:
  - disponibilidad real de untyped del tamano pedido en el pool de
    `sel4test` (el manager pide hasta 64 KiB y sel4test tiene RAM de sobra),
  - `vka_utspace_paddr()` **no** funciona en `sel4test-tests` porque los
    untypeds se registran sin paddr (`main.c:103-116`); el test cae al
    fallback `Page_GetAddress`, que en x86_64 esta disponible. Si se
    quisiera ejercitar el mecanismo primario habria que registrar los
    untypeds con paddr (el driver si los conoce:
    `sel4test-driver/src/main.c:431-435`).
  - contiguridad fisica de frames retipados (verificada en runtime por el
    cross-check con `Page_GetAddress`).

---

## 7. Problemas abiertos / limitaciones

1. El test no se ejecuto en QEMU (restriccion de no modificar el arbol).
2. El manager soporta alineacion <= 4K (igual que `page_dma.c:68-71`). Para
   alineaciones mayores habria que reservar en el vspace con
   `vspace_reserve_range_aligned()` y asegurar que el untyped tenga
   `size_bits >= log2(alignment)` (los untyped estan alineados a su tamano).
3. La deteccion de doble free es por vaddr: si el slot se reutiliza para otra
   region con el mismo vaddr, un free obsoleto podria liberar la region nueva.
   Un cliente no debe reusar buffers liberados.
4. No hay mantenimiento de cache porque x86 es coherente y el mapeo es
   uncached; en ARM habria que agregar clean/invalidate
   (`page_dma.c:160-184`).
5. Sin IOMMU no hay mitigacion real: bounce + validacion reducen superficie
   pero no impiden que un dispositivo DMA escriba fuera de rango.
6. En `sel4test-tests` el paddr via VKA no esta disponible (untypeds sin
   paddr, `main.c:103-116`); se usa el fallback `Page_GetAddress`. En un
   sistema real el allocator debe inicializarse con paddr (como el driver de
   sel4test) o usar un untyped de dispositivo de paddr conocido.
