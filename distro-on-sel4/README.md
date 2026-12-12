# Distro on seL4 (subproject)

Subproyecto de `sel4-linux-integration`: ejecutar userspace real de una distro Linux libre (base LFS/Alpine: `musl` + `busybox`, rootfs GNU/Linux) **sobre el microkernel seL4**, **sin kernel Linux** y **sin VM guest Linux**.

Estado: **en diseño/implementación temprana (M0)**. No hay imagen de escritorio booteable todavía. No se afirman resultados no verificados.

## Tesis

- Tomar userspace de distro libre/modificable (LFS/Alpine/busybox class).
- No usar kernel Linux.
- No ejecutar Linux como guest VM.
- Implementar personalidad/servidores ABI Linux en userspace de seL4 para correr binarios ELF Linux x86_64 (estáticos al inicio).
- Gráficos/IO por dispositivos libres en QEMU: `virtio-gpu`, `virtio-blk`, `virtio-net`.

## Definición de "real, no VM"

Cadena objetivo:

`QEMU hw -> seL4 kernel -> root task (personality/root server) -> /sbin/init (busybox estático) -> shell / sesión gráfica`

Ningún kernel Linux booteado/mapeado. QEMU emula hardware para seL4; no es guest Linux.

## Evidencia base (heredada de sel4-linux-integration)

- `first-build/`: `144 passed / 59 disabled` (2 cold boots, QEMU x86_64 pc99), artefactos + SHA256.
- `second-build/logs/sel4-run-green.log`: `128 passed / 59 disabled` (2026-12-08).
- Esto valida personalidad/primitivas sobre seL4 en seL4test, no un escritorio de distro.

## Ruta técnica (elegida)

**B (recomendada):** personalidad ABI Linux sobre seL4 para binarios estáticos musl/busybox sin modificar.
- A (nativa seL4): reescritura grande de libc/userspace.
- VM guest Linux sobre seL4: usable, pero no cumple la tesis "sin kernel Linux / sin VM guest".

## Milestones

- **M0:** shims syscall/fd y pasar tests pending/no verificados (`openat/write/close/read/lseek/stat/ioctl/socket/bind/poll`, luego signal/fork/wait adaptados).
- **M1:** cargar ELF Linux estático y ejecutar `hello` + `busybox sh` en QEMU (seL4 only).
- **M2:** rootfs cpio/ramfs, luego `virtio-blk` + ext2; `/dev` `/proc` mínimos.
- **M3:** `virtio-gpu` framebuffer/console + input.
- **M4:** más syscalls (futex/epoll/signals/net), paquetes userspace.
- **M5:** sesión gráfica (Wayland/X/desktop leve) sobre stack libre, sólo si M1-M4 estables.

## Licencias (solo software libre/modificable)

- seL4: GPL-2.0 (upstream kernel). Mantener licencia.
- musl: MIT.
- busybox: GPL-2.0 (mantener avisos/fuentes).
- Código nuevo de integración: preferir MIT/BSD-2-Clause, limpio (sin copiar código GPL de Linux).
- virtio: implementar desde especificación OASIS; no copiar drivers GPL de Linux.

## Qué falta para "escritorio LFS/Arch en seL4"

No es solo compilar: falta implementar la superficie ABI/servicios que esos binarios esperan (syscalls, VFS, proc, señales, futex, tty, netlink, sockets, drivers virtio, loader ELF, rootfs, init). Es trabajo de código incremental y verificable, pero grande.

## Evidencia requerida cuando exista

- Log QEMU con banner seL4 + boot userspace.
- `uname`/`/proc`/identidad mostrando entorno seL4 personality (no kernel Linux).
- Captura de pantalla/framebuffer (`QEMU screendump`) del desktop/shell gráfica.
- Scripts reproducibles.
