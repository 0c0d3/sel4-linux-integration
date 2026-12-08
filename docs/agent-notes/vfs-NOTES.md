# VFS mínimo en userspace para seL4test

## Resumen

`vfs_test.c` implementa un VFS mínimo *dentro del propio test*: una tabla
estática de file descriptors con dos backends.

| Backend | Soporte físico | Mecanismo |
|---|---|---|
| `pipe` | un frame 4K mapeado en el VSpace | ring buffer en memoria compartida + dos notifications seL4 (`data_ready`, `space_ready`) |
| `memfile` | un frame 4K mapeado en el VSpace | archivo en memoria con offset por descriptor |

No se toca el microkernel verificado: todo se construye con primitivas de
userspace (`vka`, `vspace`, `seL4_Signal`, `seL4_Poll`).

Caso de test: **`LVFS0001`**, definido con `DEFINE_TEST(...BASIC...)` como los
tests de `linux_personality.c`.

## Archivos

- `vfs_test.c` — módulo VFS + caso de test `LVFS0001` (drop-in para
  `sel4test-tests/src/tests/`).
- `NOTES.md` — este documento.

No se modificó nada bajo `<sel4test-tree>`.

## API

Los errores son negativos, estilo `errno`; las operaciones exitosas devuelven
0 o la cantidad de bytes transferidos. Ninguna función hace `assert` ni aborta.

```c
int vfs_init(vka_t *vka, vspace_t *vspace);
int vfs_open_pipe(int fds[2]);          /* fds[0] = lectura, fds[1] = escritura */
int vfs_open_memfile(size_t size);      /* devuelve fd o error                 */
int vfs_read(int fd, void *buf, size_t count);
int vfs_write(int fd, const void *buf, size_t count);
int vfs_close(int fd);
int vfs_tell(int fd);
int vfs_lseek(int fd, int offset, int whence);
int vfs_pipe_wait_caps(int fd, seL4_CPtr *data_ready, seL4_CPtr *space_ready);
```

### Códigos de error

| Código | Valor | Cuándo |
|---|---|---|
| `VFS_EBADF` | -9 | fd inválido/cerrado, o dirección incorrecta (leer del extremo de escritura y viceversa) |
| `VFS_EAGAIN` | -11 | pipe vacío con el escritor todavía abierto (lectura no bloqueante) |
| `VFS_ENOMEM` | -12 | falló la reserva de frame/notification en el kernel |
| `VFS_EFAULT` | -14 | buffer `NULL` con `count > 0`, o `fds`/punteros de salida `NULL` |
| `VFS_EBUSY` | -16 | `vfs_init` con descriptores todavía abiertos |
| `VFS_EINVAL` | -22 | tamaño de archivo inválido, `whence` inválido, seek fuera de rango |
| `VFS_EMFILE` | -24 | tabla de fds o de backends llena |
| `VFS_ENOSPC` | -28 | ring buffer del pipe lleno o archivo sin espacio |
| `VFS_ESPIPE` | -29 | `lseek` sobre un pipe |
| `VFS_EPIPE` | -32 | escritura en un pipe sin lectores |

### Tabla de descriptores

```c
typedef struct {
    int open;            /* estado                          */
    vfs_fd_type_t type;  /* PIPE_READ / PIPE_WRITE / MEMFILE */
    int backend;         /* índice en pipe_table/file_table */
    size_t offset;       /* bytes leídos/escritos por este fd */
} vfs_fd_t;
static vfs_fd_t fd_table[VFS_MAX_FDS];   /* 8 slots */
```

Cada fd tiene su propio offset (no hay "file description" compartida, así
que no hay semántica de `dup`).

### Backend pipe

La parte compartida vive en el frame mapeado:

```c
typedef struct {
    volatile uint32_t head, tail, used;
    uint8_t buf[VFS_PIPE_CAPACITY];   /* 128 bytes */
} vfs_pipe_shm_t;
```

La parte local (por CSpace) guarda los `vka_object_t` de las notifications y
copias *badged* de sus caps para señalizar. Los badges son
`VFS_BADGE_DATA` (1) y `VFS_BADGE_SPACE` (2), de modo que un hilo que espera
en la cap sin badge puede distinguir el evento.

Semántica implementada:

- `write`: copia lo que entre (escritura parcial), señaliza `data_ready`;
  `ENOSPC` si no hay espacio, `EPIPE` si no quedan lectores.
- `read`: si hay datos, los consume y señaliza `space_ready`; si está vacío:
  `EAGAIN` con escritor abierto, `0` (EOF) si ya no hay escritores.
- `close` de cada extremo decrementa el refcount; al cerrar el último extremo
  se desmapea el frame y se liberan las notifications.

### Backend memfile

`vfs_open_memfile(size)` reserva y mapea un frame (`vspace_new_pages`) y usa
como máximo `size` bytes (máximo un page = 4096). `read`/`write` avanzan el
offset del fd; `lseek` soporta `SET/CUR/END` y valida rango.

## Cobertura del test `LVFS0001`

1. fd inválidos antes de abrir nada (`EBADF`), `vfs_open_pipe(NULL)` (`EFAULT`).
2. `open` de pipe; `NULL` buffer (`EFAULT`); dirección incorrecta (`EBADF`).
3. `write` de 9 bytes, offset del escritor = 9.
4. La notification de datos se señalizó con badge 1 (`seL4_Poll`).
5. `read` en dos trozos, contenido y offsets (4 y 9).
6. La notification de espacio se señalizó con badge 2.
7. Pipe vacío ⇒ `EAGAIN`; llenado completo ⇒ escrituras parciales y luego
   `ENOSPC`; tras liberar espacio, nueva escritura OK.
8. `close` del escritor ⇒ `EBADF` al reusarlo y al cerrarlo de nuevo; drenaje
   y EOF (`0`); `close` del lector ⇒ `EBADF`.
9. Segundo pipe: cerrar el lector y escribir ⇒ `EPIPE`.
10. `open` de memfile; `write`, offset, EOF en el offset de escritura,
    `lseek`, lecturas parciales con contenido y offsets verificados.
11. Llenado del archivo ⇒ `ENOSPC`; seeks inválidos ⇒ `EINVAL`; tercera
    apertura ⇒ `EMFILE`; `close` ⇒ `EBADF` al reusar; tamaños inválidos
    ⇒ `EINVAL`.

Todas las comprobaciones usan `test_eq`/`test_check` (no fatales): un fallo se
reporta y el test continúa, sin matar el proceso.

## Integración

- Copiar `vfs_test.c` a `projects/sel4test/apps/sel4test-tests/src/tests/`.
  El `CMakeLists.txt` de sel4test-tests ya hace `GLOB` de `src/tests/*.c`, así
  que no hace falta tocar nada más.
- El test usa `env->vka` y `env->vspace`; no requiere hardware, hilos helper
  ni configuración específica de plataforma.
- Verificación de compilación realizada **fuera** del árbol compartido:
  se extrajeron `FLAGS`/`INCLUDES` del bloque de `linux_personality.c.obj` en
  `build/build.ninja` y se compiló con salida en
  `<build-work>/agents/vfs/`. Compila sin errores ni warnings propios
  (con `-Wall -Wextra`). No se ejecutó bajo QEMU desde este subagente.

## Riesgos y limitaciones

1. **Sin sincronización para múltiples hilos/SMP.** El ring buffer usa
   `volatile` pero no hay locks ni barreras de memoria. En x86 (TSO) un
   productor/consumidor único suele funcionar; en ARM hacen falta barreras
   o un mutex de `libsel4sync`. El test es monohilo a propósito.
2. **Las capabilities son locales al CSpace.** El frame compartido sí puede
   mapearse en otro proceso, pero las notifications habría que
   mintarlas/copiarlas en su CSpace. No se puede compartir `vka_object_t`
   entre procesos tal cual.
3. **Lectura de pipe no bloqueante.** Devuelve `EAGAIN`/EOF en vez de
   bloquear en `data_ready`. Un VFS real necesitaría `select`/`poll` o un
   hilo que espere; `vfs_pipe_wait_caps` expone las caps para eso.
4. **Un solo page por memfile** (máx. 4096 bytes) y sin crecimiento.
5. **Estado estático y no reentrante.** `vfs_init` no puede llamarse dos
   veces con fds abiertos (`EBUSY`); las tablas son globales al proceso.
6. **Fugas si el test aborta a mitad de camino.** `close` libera frames y
   notifications, pero un retorno temprano sin cerrar dejaría recursos
   retenidos hasta que termine el proceso de test (que es el comportamiento
   habitual en sel4test).
7. **Sin namespace de paths, permisos, `dup`, `fcntl`, `stat`.** Es un VFS
   mínimo, no un sistema de archivos.
8. **Los objetos vka se liberan en `close`**, a diferencia del estilo
   "leaky" de `linux_personality.c`; si el entorno de sel4test no soporta
   liberar untyped en runtime, habría que volver a asignaciones leaky.

## Confianza

- **Compilación: alta.** Compilado contra los headers reales del árbol x86_64
  con los flags exactos del proyecto, sin errores ni warnings propios.
- **Semántica de la API: media-alta.** Las rutas de error y los offsets están
  cubiertos por el test; el código es simple y revisado a mano.
- **Ejecución en runtime: media.** No se corrió en QEMU desde este subagente
  (la regla es no compilar/construir en el árbol compartido). Falta ejecutar
  `LVFS0001` integrado para confirmar asignación/liberación de objetos y el
  handshake de notifications en el entorno real.

## Problemas abiertos

- Ejecutar `LVFS0001` en QEMU dentro del árbol de build existente (fuera del
  alcance de este subagente).
- Decidir si el pipe debe bloquear en `read` o mantenerse no bloqueante con
  `EAGAIN` + `poll`.
- Si se quiere uso multihilo real, añadir un mutex de `libsel4sync` (o
  barreras de memoria para SPSC) al ring buffer.
