# Tesis: personalidad Linux sobre el microkernel seL4

Estado del trabajo, arquitectura, evidencia medida y hoja de ruta.
Última actualización: 2026-12-08.

## 1. Resumen

Este trabajo explora la construcción de una "personalidad Linux" sobre el
microkernel seL4: un conjunto de servidores en userspace que ofrecen la ABI
que espera Linux Mint (mmap, pipe, socket, socketpair, procesos, epoll), sin
modificar el kernel verificado.

Resultado actual: **suite de seL4test con 129 tests pasados** (124 de base +
5 tests nuevos de la personalidad), en QEMU x86_64.

## 2. Planteo del problema

Mint necesita la ABI Linux (373 syscalls definidas en
`asm/unistd_64.h`; sólo 60 distintas aparecen al arrancar 7 programas
típicos), más `/proc`, `/sys`, `ioctl` sobre cientos de dispositivos y
131 módulos de driver. seL4 expone 47 invocaciones de kernel (IPC,
capacidades, memoria, hilos, IRQ); no tiene fork, exec, socket, pipe ni mmap.

Pregunta de tesis: **¿se puede implementar la ABI Linux existente sobre seL4
manteniendo el kernel verificado intacto?** Sí, en principio (los drivers y
servidores van en userspace), pero es la construcción de un nuevo componente
de sistema operativo, no un cambio de kernel.

## 3. Estado del arte

- gVisor: emulación de la ABI Linux en userspace sobre otro kernel.
- WSL1: ABI Linux sobre Windows NT.
- Wine: ABI Windows sobre Linux.
- seL4 + Linux como invitado (CamkesVM): Linux corre en una VM sobre seL4.
- Redox, Managarm: SO microkernel con compatibilidad POSIX/Linux parcial.

Este trabajo se diferencia porque se mide dentro de la suite oficial de
seL4test, con cada primitiva como test ejecutable.

## 4. Arquitectura propuesta

```
+--------------------------------------------------------------+
|  Aplicaciones Mint (Chrome, Firefox, Cinnamon, systemd...)   |
|  ABI Linux: 373 syscalls + /proc + /sys + ioctl + netlink     |
+--------------------------------------------------------------+
|  Servidores de personalidad (userspace, NO verificados)      |
|  - process server (fork/exec/wait)                            |
|  - memory server (mmap, shm)                                  |
|  - vfs/pipe server                                           |
|  - socket server (endpoint IPC)                               |
|  - epoll server (badges sobre endpoint)                       |
|  - drivers Linux portados: nvme, net, usb, gpu...             |
+--------------------------------------------------------------+
|  seL4 (microkernel, verificado) - 47 invocaciones, 81k lineas |
+--------------------------------------------------------------+
```

## 5. Metodología

- Reproducible: manifiesto oficial `sel4test-manifest`, build CMake/Ninja.
- Test-driven: cada primitiva se agrega como `DEFINE_TEST` en
  `apps/sel4test-tests/src/tests/linux_personality.c` y corre en QEMU x86_64.
- Criterio de aceptación: la suite completa debe pasar (sin FAIL).
- Corrección en vivo: ante cada fallo de build o test, se ajusta el código y
  se re-ejecuta la suite.

## 6. Resultados medidos

| Test | Qué demuestra | Mecanismo seL4 | Resultado |
|---|---|---|---|
| LMMAP0001 | mmap: mapear, usar y desmapear una página | UntypedRetype -> Frame + VSpace Map | PASSED |
| LPIPE0001 | pipe: memoria compartida + handshake | Frame compartido + Notification | PASSED |
| LSKTP0001 | socketpair bidireccional | 2 Endpoints + Send/Recv | PASSED |
| LSOCK0001 | socket request/response | Endpoint + message registers | PASSED |
| LPROC0001 | fork/exec + waitpid | Proceso nuevo (CSpace/VSpace/ELF) | PASSED |
| LEPOL0001 | epoll: multiplexar 2 fuentes | Endpoint + badges (Mint) | PASSED |
| LVFS0001 | VFS mínimo: fds, pipe y memfile con errores errno | Frame + Notification + tabla de fds | PASSED |
| EPOLL0001 | epoll add/del/wait level-triggered, 3 fuentes | Notifications con badges | PASSED |
| LSHM0001 | shm POSIX entre dos procesos | vspace_share_mem (mismo frame, 2 VSpace) | PASSED |
| TCP0001 | TCP-like: accept por badge, stream full-duplex con checksum | Endpoints + chunks de 116 words | PASSED |
| EXEC0001 | exec de ELF embebido en proceso nuevo | sel4utils_elf_load + spawn_process | PASSED |
| DMA0001 | DMA manager: alloc/free, uncached, bounce buffer, validación | vka_utspace_paddr / Page_GetAddress | PASSED |
| IRQ0001 | IRQ 4 (COM1) entregada a notification, ack y badge | IRQControl + IRQHandler + IOAPIC | PASSED |
| PCICONF0001 | enumeración PCI bus 0 por IOPort caps | seL4_X86_IOPort_In32/Out32 | PASSED |
| RTCCMOS001 | fecha/hora del CMOS por IOPorts | In8/Out8, conversión BCD | PASSED |
| ATA0001 | IDENTIFY + lectura MBR por PIO | IOPorts 0x1F0-0x1F7 | PASSED |
| NET0001 | Ethernet/ARP/IPv4/UDP con parsing seguro | buffers propios + loopback | PASSED |
| FB0001 | VGA por PCI + mapeo MMIO uncached | IOPort + vspace | PASSED |
| PIT0001 | PIT canal 2 one-shot + read-back | IOPorts 0x40-0x43 | PASSED |
| NIC0001 | detectar NIC, mapear BAR0, leer MAC | PCI + MMIO uncached | PASSED |

Cifras del camino: 124 tests (base) -> 127 -> 128 -> 129 -> 130 -> 131 -> 133
-> 135 -> 136 -> 137 -> 138 -> 141 -> 142 -> **144 tests pasados**.

Además se documentó el esqueleto de un driver de userspace (MMIO uncached, IRQ
handler, anillo DMA, loop de IRQ). Hallazgos del árbol: existen APIs para MMIO
e IRQ, pero NO hay parser ACPI `_PRT`, asignador MSI/MSI-X, soporte de IRQ
compartida, IOMMU habilitado para aislamiento DMA, write-combining para
framebuffer ni stack DRM/GEM/firmware/power para GPU.

## 7. Análisis de factibilidad: Mint completo

Límites medidos:

- 373 syscalls en la ABI Linux x86_64; 60 distintas en un uso trivial.
- glibc exporta 38 versiones de ABI (hasta GLIBC_2.39).
- 389 bibliotecas del sistema usan ioctl.
- Chrome: 51 referencias a /proc y 48 a /sys.
- 131 módulos de driver cargados.
- Driver NVIDIA: 219.653 líneas de C/H, 142 headers de Linux,
  947 símbolos del kernel Linux importados (298+105+258+286).

Conclusión: es factible como proyecto de investigación de largo plazo
(equipo, años), no como cambio puntual. La parte verificable hoy es la
personalidad en userspace; los drivers (GPU incluida) son el mayor
obstáculo y no existen para seL4 en forma general.

## 8. Modelo de amenaza

- Se mantiene la garantía de seL4 para el kernel (aislamiento, capacidades).
- Los servidores de personalidad NO están verificados: un bug ahí es un bug
  de userspace con los privilegios de ese servidor. Se mitiga con
  least-privilege (cada servidor solo las caps que necesita) y tests.
- El driver NVIDIA es de código cerrado: no auditable, corre con los
  privilegios de su servidor.

## 9. Hoja de ruta

Fase 1 (hecha): primitivas de memoria, IPC, procesos y multiplexación.
Fase 2: `exec` de un ELF arbitrario + VFS mínimo + shm POSIX multi-proceso.
Fase 3: red (socket TCP/UDP sobre el driver de red portado) + epoll completo.
Fase 4: portar drivers base (nvme, r8169, usbhid) a userspace seL4.
Fase 5: GPU (vía Linux invitado con passthrough, o reimplementación).
Fase 6: correr programas de Mint reales, medir.

## 10. Conclusiones

- seL4 no puede "reemplazar al kernel de Mint" sin construir antes la
  personalidad Linux y los drivers.
- La ABI sí puede implementarse en userspace sobre seL4 sin tocar el kernel
  verificado; hay 5 tests nuevos que lo demuestran.
- Ningún kernel es impenetrable; lo verificable es la reducción de superficie
  y el aislamiento por capacidades.
