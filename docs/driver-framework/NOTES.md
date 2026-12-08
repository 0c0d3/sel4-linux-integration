# Notas: driver en userspace seL4 (x86_64 / pc99)

Alcance: investigación hecha leyendo el árbol compilado de seL4test en
`<sel4test-tree>` (sin modificarlo). Los entregables están en
`<build-work>/agents/driver/`:

- `driver_skeleton.c` — esqueleto comentado (MMIO, IRQ, notificación, anillo).
- `NOTES.md` — este documento.

Todas las referencias `archivo:línea` son relativas a `<sel4test-tree>/`.

## 0. Plataforma de este árbol

- x86_64, plataforma pc99:
  `kernel/gen_config/kernel/gen_config.h:9,14-16,39,57`
- Controlador de IRQ: IOAPIC (`CONFIG_IRQ_IOAPIC`), 1 IOAPIC:
  `kernel/gen_config/kernel/gen_config.h:90,93`
- IOMMU y VT-x deshabilitados:
  `kernel/gen_config/kernel/gen_config.h:99,101`
- Sin MCS (`CONFIG_KERNEL_MCS` deshabilitado):
  `kernel/gen_config/kernel/gen_config.h:71`

Consecuencia: el camino realista para un driver es MMIO de dispositivo +
IRQ por IOAPIC (o MSI), sin IOMMU y sin virtualización.

## 1. APIs de MMIO en userspace

### 1.1 Kernel ABI

- `seL4_X86_Page_Map(frame, vspace, vaddr, rights, attr)`
  `build/libsel4/include/interfaces/sel4_client.h:850`
- Atributos `seL4_X86_VMAttributes`:
  `kernel/libsel4/arch_include/x86/sel4/arch/types.h:30-38`
  - `Default = 0` (WriteBack)
  - `CacheDisabled = 2`
  - `Uncacheable = 3`
  - `WriteCombining = 4`
- Para registros de dispositivo se usa típicamente `CacheDisabled`.
- El frame de MMIO se obtiene de un **device untyped** del bootinfo
  (`seL4_UntypedDesc.isDevice`:
  `kernel/libsel4/include/sel4/bootinfo_types.h:46-51`).

### 1.2 VKA + VSpace

- `vka_alloc_frame_at(vka, size_bits, paddr, &frame)`
  `projects/seL4_libs/libsel4vka/include/vka/object.h:212-217`
  → `vka_utspace_alloc_at`
  `projects/seL4_libs/libsel4vka/include/vka/vka.h:253`
- `vka_alloc_frame_maybe_device(vka, size_bits, can_use_dev, &frame)`
  `projects/seL4_libs/libsel4vka/include/vka/object.h:206-210`
  (para memoria no-device, p.ej. anillos DMA)
- `vspace_map_pages(vspace, caps, cookies, rights, num, size_bits, cacheable)`
  `projects/seL4_libs/libsel4vspace/include/vspace/vspace.h:571-594`
  (documentación del parámetro `cacheable` en 556-569).
- `vspace_new_pages_at_vaddr_with_config(...)` permite `can_use_dev`:
  `projects/seL4_libs/libsel4vspace/include/vspace/vspace.h:596-608`;
  implementación `projects/seL4_libs/libsel4utils/src/vspace/vspace.c:300-334`
  (`vka_alloc_frame_maybe_device` en 310).
- La selección de atributos según `cacheable` está en
  `projects/seL4_libs/libsel4utils/src/mapping.c:31-32`, y la llamada final a
  `seL4_X86_Page_Map` en `mapping.c:48` (wrapper `sel4utils_map_page` en 86-91).
- En x86: `Uncached == seL4_X86_CacheDisabled`
  `projects/seL4_libs/libsel4vspace/arch_include/x86/vspace/arch/page.h:34-37`.

### 1.3 libsel4platsupport

- `sel4platsupport_alloc_frame_at(vka, paddr, size_bits, &frame)`
  `projects/seL4_libs/libsel4platsupport/src/device.c:41-50`
- `sel4platsupport_map_frame_at(vka, vspace, paddr, size_bits, &frame)`
  `projects/seL4_libs/libsel4platsupport/src/device.c:52-65`
  (`vspace_map_pages(..., cacheable=0)` en 59).
- `sel4platsupport_new_io_mapper(vspace, vka, &io_mapper)`
  `projects/seL4_libs/libsel4platsupport/src/io.c:252-267`.

### 1.4 libplatsupport (lo que usa un driver normal)

- `ps_io_map(&io_ops.io_mapper, paddr, size, cached, flags)`
  `projects/util_libs/libplatsupport/include/platsupport/io.h:72-82`
- `ps_io_unmap`
  `projects/util_libs/libplatsupport/include/platsupport/io.h:84-92`
- `ps_pmem_map(&io_ops, region, cached, flags)` / `ps_pmem_unmap`
  `projects/util_libs/libplatsupport/include/platsupport/pmem.h:37-44,54-56`
- `ps_io_ops_t` agrupa `io_mapper`, `io_port_ops`, `dma_manager`, `io_fdt`,
  `malloc_ops` e `irq_ops`:
  `projects/util_libs/libplatsupport/include/platsupport/io.h:490-502`.

Implementación real del mapeo en este árbol:
`projects/seL4_libs/libsel4platsupport/src/io.c:130-224`
- frame de dispositivo en el paddr: `vka_utspace_alloc_at` (`io.c:168`)
- mapeo uncached: `vspace_map_pages` (`io.c:181-183`)
- nota: `ps_mem_flags_t` se ignora en `io.c:195-196` (no hay write-combining
  aunque se pase `PS_MEM_HW`).

Ejemplo de driver serial MMIO: `projects/util_libs/libplatsupport/src/chardev.h:22-32`
mapea con `ps_io_map(..., 0 /* uncached */, PS_MEM_NORMAL)`.

## 2. APIs de IRQ en userspace

### 2.1 Kernel ABI

- `seL4_IRQControl_Get(irqControl, irq, root, index, depth)`
  `build/libsel4/include/interfaces/sel4_client.h:4754`
- `seL4_IRQControl_GetIOAPIC(irqControl, root, index, depth, ioapic, pin,
  level, polarity, vector)`
  `build/libsel4/include/interfaces/sel4_client.h:1693`
- `seL4_IRQControl_GetMSI(irqControl, root, index, depth, pci_bus, pci_dev,
  pci_func, handle, vector)`
  `build/libsel4/include/interfaces/sel4_client.h:1765`
- `seL4_IRQHandler_SetNotification(handler, ntfn)`
  `build/libsel4/include/interfaces/sel4_client.h:4862`
- `seL4_IRQHandler_Ack(handler)`
  `build/libsel4/include/interfaces/sel4_client.h:4808`
- `seL4_IRQHandler_Clear(handler)`
  `build/libsel4/include/interfaces/sel4_client.h:4916`

El cap `IRQControl` está en el slot 4 del CNode raíz:
`kernel/libsel4/include/sel4/bootinfo_types.h:19`.
`simple_get_irq_ctrl()` lo expone:
`projects/seL4_libs/libsel4simple/include/simple/simple.h:418-421`.

Semántica del kernel:
- Al llegar la IRQ, el kernel la **enmascara** y señala la notificación con el
  badge del cap bindeado:
  `kernel/src/object/interrupt.c:200-280` (señal 224-225, máscara 231-235).
- `Ack` **desenmascara**:
  `kernel/src/object/interrupt.c:134-165` (`maskInterrupt(false, irq)` en 162).
- Borrar el último cap del handler deja la IRQ inactiva y enmascarada:
  `kernel/src/object/interrupt.c:186-198,287-297`.
- En x86 el `irq` que pasa el usuario se desplaza por `irq_user_min`
  (`0x20 + 16 = 48`) y el vector se calcula como `irq + 0x20`:
  `kernel/src/arch/x86/object/interrupt.c:102-110,118`
  `kernel/include/plat/pc99/plat/machine.h:20,30-34,53-56`
  → el parámetro llamado `vector` de la API es en realidad un identificador
  de IRQ; debe ser único. Para IOAPIC, el pin/GSI va aparte
  (`kernel/src/arch/x86/object/interrupt.c:133-146`).
- Un solo handler por IRQ: si ya está activo devuelve `seL4_RevokeFirst`
  (`kernel/src/arch/x86/object/interrupt.c:112-116`). **No hay IRQ sharing.**
- Para MSI el kernel no valida el vector: "we ignore the vector and trust the
  user" (`kernel/src/arch/x86/object/interrupt.c:148-181`, en 154-155).

### 2.2 simple / libsel4simple-default

- `simple_get_IRQ_handler(simple, irq, path)`
  `projects/seL4_libs/libsel4simple/include/simple/simple.h:299-309`
- x86: `projects/seL4_libs/libsel4simple-default/src/arch/x86/default.c`
  - `get_ioapic`: 19-26 → `seL4_IRQControl_GetIOAPIC` (24)
  - `get_irq`: 28-58 → heurística ISA/PCI (31-54) o
    `seL4_IRQControl_Get` si no hay IOAPIC (56)
  - `get_msi`: 60-67 → `seL4_IRQControl_GetMSI` (65)
- `simple_default_get_irq` es heurístico porque no hay ACPI _PRT:
  `default.c:31-54` (irq 0 → GSI 2; <16 ISA edge alta; >=16 PCI level baja).

### 2.3 libsel4platsupport / libplatsupport

- `sel4platsupport_copy_irq_cap(vka, simple, &ps_irq, &cspacepath)`
  `projects/seL4_libs/libsel4platsupport/src/device.c:15-39`
  (llama `simple_get_IRQ_handler` en 29).
- `ps_irq_t` (tipos `PS_NONE/PS_MSI/PS_IOAPIC/PS_INTERRUPT/...`):
  `projects/util_libs/libplatsupport/include/platsupport/irq.h:21-67`.
- En pc99 sólo `PS_MSI` y `PS_IOAPIC` llegan a `arch_simple`:
  `projects/seL4_libs/libsel4platsupport/src/plat/pc99/device.c:13-26`.
- Interfaz IRQ de sel4platsupport (registrar/pair/wait/handle):
  `projects/seL4_libs/libsel4platsupport/src/irq.c:547-943`
  - mint con badge + `SetNotification` + `Ack`: 209-282 (240, 247, 257)
  - `seL4_Wait` sobre la notificación: 884-913 (907)
  - nota: la interfaz **no es thread-safe**
    `projects/seL4_libs/libsel4platsupport/include/sel4platsupport/irq.h:40-42`.
- `ps_irq_register/unregister`: `projects/util_libs/libplatsupport/include/platsupport/irq.h:125-142`.
  **Importante:** `ps_irq_register` sólo crea el cap IRQHandler; no bindea
  ninguna notificación (`irq.c:284-326`). El binding se hace con
  `sel4platsupport_irq_set_ntfn` (`irq.c:716-740`), con
  `sel4platsupport_irq_provide_ntfn` (`irq.c:605-630`) o a mano.
  Ejemplo real de ese par register + set_ntfn:
  `projects/seL4_libs/libsel4utils/src/irq_server/irq_server.c:83-90`.

## 3. Qué hace libplatsupport en drivers existentes

- **Serial MMIO (FVP/PL011)**:
  `projects/util_libs/libplatsupport/src/plat/fvp/serial.c:52-74`.
  `uart_init` mapea con `chardev_map` (57), usa `dev->vaddr` (64) y limpia la
  IRQ leyendo/escribiendo `UARTICR` en `uart_handle_irq` (47-50).
  `chardev_map` → `ps_io_map` uncached: `src/chardev.h:22-32`.
- **Serial pc99**: es de puertos de I/O, no MMIO:
  `projects/util_libs/libplatsupport/src/plat/pc99/serial.c:38-92` (in/out),
  `uart_init` 99-167, `uart_handle_irq` 94-97.
- **Timer GPT (i.MX)**:
  `projects/util_libs/libplatsupport/src/mach/imx/gpt.c`
  - mapeo de registros: `ps_pmem_map` en 260
  - registro de IRQ: `ps_irq_register` en 275
  - callback: 198-216; limpia status en 210 y hace `acknowledge_fn` en 212
  - teardown: `ps_io_unmap` 370 y `ps_irq_unregister` 374.
- **Timer pc99 (HPET/PIT)**:
  `projects/util_libs/libplatsupport/src/plat/pc99/ltimer.c:293-294`
  (registro de IRQ) y 314 (`ps_pmem_map` del HPET).
- **virtio-net (libethdrivers)**:
  `projects/util_libs/libethdrivers/src/virtio_pci.c`
  - acceso a registros por puertos de I/O: 58-92
  - init de anillos: 143-182; init del dispositivo: 184-219
  - RX: 259-293; TX completado: 240-257; RX completado: 295-313
  - TX: 315-356; poll: 358-363; atención de IRQ: 365-371
  - limitación: es virtio legacy por I/O ports; `mmio_base` se guarda en 389
    pero no se usa.
- **e1000 (pc99)**:
  `projects/util_libs/libethdrivers/src/plat/pc99/intel.c`
  - anillos de descriptores: 742-782
  - `handle_irq`: 942-984
  - callback IRQ + ack: 995-1007
  - `ps_irq_register`: 1036-1043.
- **Cableado de IRQ en una app real (sel4test-driver)**:
  `projects/sel4test/apps/sel4test-driver/src/main.c:544-589`
  - `sel4platsupport_copy_irq_cap`: 556
  - `vka_alloc_notification`: 562
  - mint con badge: 571-572
  - `seL4_IRQHandler_SetNotification`: 576-577
  - `seL4_IRQHandler_Ack`: 581
  - espera: `seL4_Wait`: `src/timer.c:65-76` (69)
  - ack en el callback: `src/timer.c:42`.
- **Helper compacto de binding**:
  `projects/seL4_libs/libsel4platsupport/src/timer.c:64-82`
  (mint 71, SetNotification 76, Ack 79; orden explicado en 74-75).

## 4. Qué falta para un driver real de red/GPU

Red (virtio-net/e1000):
1. **Descubrimiento y routing**: `libpci` sólo escanea y lee BARs e
   `interrupt_line` (`projects/util_libs/libpci/src/pci.c:106-109`). No hay
   parser ACPI _PRT: la heurística de `simple-default.c:31-54` puede asignar
   mal el GSI, el trigger o la polaridad.
2. **MSI/MSI-X**: el kernel acepta `GetMSI` pero no asigna vectores ni
   programa la capability MSI/MSI-X; hay que escribir la tabla MSI-X (MMIO),
   enmascarar/desenmascarar y elegir `handle`/vector únicos. Para MSI-X hacen
   falta varios caps IRQ y un dispatch por vector.
3. **IRQ sharing**: PCI INTx comparte línea entre dispositivos en hardware
   real; seL4 no permite compartir (`x86/object/interrupt.c:112-116`). Hay que
   usar MSI/MSI-X o implementar un dispatcher compartido fuera del kernel.
4. **DMA**: `sel4platsupport_new_io_ops` no inicializa `dma_manager`
   (`io.c:324-362`, memset en 326). Hay que crear uno
   (`sel4utils_new_page_dma_alloc`), respetar contigüidad física y usar la
   `paddr` en descriptores. Con `CONFIG_IOMMU` deshabilitado no hay
   aislamiento: el dispositivo puede escribir en cualquier memoria física.
5. **Integración de stack**: existen lwip y picotcp en `util_libs`, pero no
   hay un daemon/event loop estándar que combine IRQ de seL4 con el stack;
   hay que escribirlo (o usar `libethdrivers/src/lwip.c` como base).
6. **Zero-copy/multi-cola/offloads**: no hay infraestructura; el driver
   skeleton sólo muestra un anillo simple.
7. **Configuración de PCI**: habilitar MEMORY + bus master y programar BARs
   requiere escribir config space, que el helper no expone (usar
   `libpci_iowrite`).

GPU:
1. No hay DRM/GEM/TTM ni framework de memoria gráfica; habría que portar
   conceptos de Linux DRM (command submission, fencing, VRAM, MMU de GPU).
2. No hay cargador de firmware ni gestión de power/clock en x86 userspace.
3. El MMIO de GPU es enorme y necesita MMU de IOMMU para seguridad; aquí
   `CONFIG_IOMMU` está deshabilitado.
4. Sin framebuffer write-combining real: `PS_MEM_HW` se ignora
   (`io.c:195-196`), aunque el mapeo uncached sí es posible.
5. No hay soporte de VGA/display en el árbol más allá del EGA de texto
   (`projects/util_libs/libplatsupport/src/plat/pc99/ega.c`).
6. En QEMU x86 no hay una GPU real por defecto; un driver GPU realista
   necesitaría passthrough (VFIO-like), que este kernel no ofrece con VT-d
   deshabilitado.

Otros huecos generales:
- No hay FDT en x86: `sel4platsupport_new_fdt_ops` deja `cookie = NULL` si no
  hay FDT (`io.c:287-315`), así que `ps_fdt_*` no sirve en pc99.
- El acceso a puertos de I/O pide y borra un cap por cada in/out
  (`arch/x86/io_port_ops.c:33,81`): costoso.
- No hay gestión de energía/ACPI AML (sólo walker de tablas).
- `sel4platsupport_new_io_ops` no inicializa `io_port_ops` ni `dma_manager`
  (ver arriba).
- Los frames de dispositivo son de asignación exclusiva: el comentario de
  `projects/sel4test/apps/sel4test-driver/src/main.c:618-631` explica que el
  VKA sólo entrega un cap por frame de dispositivo; hay que administrar su
  propiedad.

## 5. Riesgos

1. **Interrupt storm**: si se hace `Ack` antes de limpiar el ISR del
   dispositivo, una IRQ de nivel se re-dispara. El kernel enmascara al
   entregar y desenmascara en `Ack` (`kernel/src/object/interrupt.c:231-235,134-165`).
2. **Carrera de binding**: `SetNotification` antes de `Ack`
   (`libsel4platsupport/src/timer.c:74-75`).
3. **Vector/GSI equivocado**: la heurística de `simple-default.c:31-54` no lee
   ACPI; un GSI incorrecto puede pisar otra IRQ.
4. **Sin sharing**: dos drivers no pueden recibir la misma IRQ.
5. **Sin IOMMU**: un driver/bug/dispositivo malicioso puede corromper memoria
   física de otros procesos.
6. **Atributos de MMIO**: mapear registros como cached produce lecturas
   obsoletas o efectos laterales incorrectos; usar `cached=0`
   (`mapping.c:31-32` → `seL4_X86_CacheDisabled`).
7. **Orden de memoria en el anillo**: el compilador/CPU pueden reordenar;
   usar `volatile` para MMIO y barreras al publicar índices
   (`virtio_pci.c:286-288,348-353`).
8. **Direcciones físicas vs virtuales**: los descriptores llevan `paddr`
   (`virtio_ring.h:63-72`), no el vaddr del mapeo.
9. **Fugas de caps**: si no se borra el cap IRQHandler, la IRQ queda activa y
   un segundo intento devuelve `seL4_RevokeFirst`
   (`kernel/src/arch/x86/object/interrupt.c:112-116`).
10. **DMA no coherente**: en x86 las ops de caché son no-ops
    (`sel4utils/arch_include/x86/.../cache.h:10-23`), pero en ARM habría que
    hacerlas.
11. **DMA sólo 4K/potencia de 2**: `page_dma.c:68-80` redondea tamaño a
    potencia de 2 y no soporta alineación > 4K.
12. **Badge limitado**: `seL4_BadgeBits` IRQs por notificación
    (`sel4platsupport/irq.h:32-36`).

## 6. Confianza

- **Alta**: firmas de API y líneas citadas (leídas directamente del árbol);
  configuración de plataforma (pc99, IOAPIC, sin IOMMU/VTX); flujo
  IRQControl → IRQHandler → SetNotification → Ack; necesidad de mapeo
  uncached para MMIO.
- **Media**: interpretación del parámetro `vector` en x86 (el kernel lo trata
  como identificador de IRQ y suma `irq_user_min`); verificado en código,
  pero no probado en ejecución. También es media la afirmación de que
  `libpci` + heurística alcanza para virtio/e1000 en QEMU: depende de la
  configuración concreta de QEMU.
- **Baja**: detalles de un driver GPU real; no hay código ni framework en el
  árbol para sostener un diseño concreto.

No se compiló ni ejecutó el esqueleto; no se hizo ninguna prueba en QEMU.

## 7. Problemas abiertos

1. Confirmar experimentalmente qué BAR/IRQ asigna QEMU a virtio-net y e1000
   en esta imagen de seL4test.
2. Escribir/portar un parser ACPI _PRT para obtener GSI, trigger y polaridad
   correctos.
3. Definir un asignador de vectores/IRQs para MSI/MSI-X y un dispatcher de
   IRQ compartidas si se necesita INTx.
4. Integrar `sel4utils_new_page_dma_alloc` (o un DMA manager con IOMMU) en el
   bootstrap y definir el modelo de memoria DMA del driver.
5. Decidir el modelo de threading: el driver IRQ no es thread-safe
   (`sel4platsupport/irq.h:40-42`); ¿un thread por driver? ¿un servidor de
   IRQs central?
6. Ver si el `mmio_base` de virtio (moderno) requiere portar el driver de
   libethdrivers, que hoy es legacy por I/O ports (`virtio_pci.c:58-92,389`).
7. Evaluar write-combining para framebuffer/GPU: hoy `PS_MEM_HW` se ignora
   (`io.c:195-196`).
