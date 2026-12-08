# Módulo "socket TCP-like" sobre endpoints seL4

**Archivo:** `<build-work>/agents/tcp/tcp_test.c`
**Test:** `DEFINE_TEST(TCP0001, "TCP-like: listen/accept por badge + stream bidireccional con checksum", ...)`
**Árbol de referencia (sólo lectura):** `<sel4test-tree>`

---

## 1. Objetivo

Mostrar cómo se construyen en userspace las primitivas de un socket TCP-like
(`listen`, `accept`, `send`, `recv` full-duplex, `close`) usando únicamente IPC
message-based de seL4 (endpoints), sin tocar el microkernel verificado.

El test valida:

1. `listen` = `seL4_Recv` bloqueante sobre un endpoint de escucha.
2. `accept` = handshake `MSG_CONNECT` / `MSG_ACCEPT`, con identificación del
   cliente por **badge** (puesto por el kernel, no falsificable por el cliente)
   y rechazo de conexiones sin badge (`MSG_REFUSE`).
3. Transferencia bidireccional de un buffer multi-palabra con **troceado**
   (por el límite `seL4_MsgMaxLength`), checksum por trozo y checksum total.
4. Integridad extremo a extremo: el servidor transforma el buffer y el cliente
   verifica palabra por palabra contra la transformación esperada.
5. Cierre ordenado `MSG_CLOSE` / `MSG_CLOSE_ACK`.

---

## 2. Cómo se emula `accept` (seL4 no es un stream)

En Linux una conexión TCP es un objeto kernel con estado y un stream de bytes.
En seL4 **no hay conexiones ni streams**: sólo hay endpoints y mensajes con
rendezvous. La analogía es:

| TCP / POSIX        | seL4                                                        |
|--------------------|-------------------------------------------------------------|
| `listen(fd)`       | `seL4_Recv(listen_ep, &badge)` bloqueante                    |
| `accept()`         | primer mensaje del protocolo (`MSG_CONNECT`) validado       |
| identidad del peer | `badge` del cap del endpoint usado por el remitente          |
| `accept()` devuelve fd | `MSG_ACCEPT` con id de conexión (+ opcionalmente un cap) |
| `send()/recv()`    | `seL4_Send` / `seL4_Recv` sobre endpoints por conexión        |
| `close()`          | `MSG_CLOSE` / `MSG_CLOSE_ACK`                                |

Puntos importantes:

- **No existe `accept` como syscall.** El servidor simplemente está en `Recv`;
  el primer mensaje que llega es el intento de conexión. La "conexión" es
  estado de userspace (acá, un id de sesión y dos endpoints de datos).
- **El badge es la identidad.** El test crea copias badged del cap del
  endpoint de escucha (`vka_cnode_mint(...)`, badges `0x11` y `0x22`) y el
  servidor compara el badge recibido. Un cap sin badge llega como badge `0`,
  y el servidor lo rechaza.
- **Otra opción: accept devolviendo un cap.** seL4 permite adjuntar caps a un
  mensaje (`seL4_SetCap`, `functions.h:76`); el receptor las copia desde su
  IPC buffer a su CSpace. Eso permitiría devolver un endpoint badged por
  conexión (más cercano a un fd real). En este test se usa id de sesión +
  endpoints pasados como CPtr en MRs porque cliente y servidor comparten
  CSpace (helper thread), lo que mantiene el test simple y determinista.
  Para un servidor multi-proceso habría que transferir los caps de verdad.
- **Full-duplex:** se usan dos endpoints por conexión, `c2s` y `s2c`. Un solo
  endpoint es unidireccional en la práctica (cola única): mezclar sentidos
  exigiría multiplexar por label, lo que complica el protocolo.

---

## 3. Protocolo implementado

Los mensajes llevan el tipo en el **label** de `seL4_MessageInfo_t` y los datos
en los message registers (MRs).

### `MSG_CONNECT` (cliente -> `listen_ep`, vía `seL4_Call`)

| MR  | Contenido                                  |
|-----|--------------------------------------------|
| 0   | id de sesión (distinto de 0)               |
| 1   | CPtr del endpoint `c2s` (cliente -> servidor) |
| 2   | CPtr del endpoint `s2c` (servidor -> cliente) |
| 3   | cantidad de palabras del buffer            |
| 4   | checksum del buffer                       |

`seL4_Call` es clave: el servidor obtiene un reply cap y puede contestar con
`seL4_Reply` (non-MCS). Un `seL4_Send` no tendría reply cap.

### `MSG_ACCEPT` (servidor -> cliente, `seL4_Reply`)

| MR  | Contenido                                     |
|-----|-----------------------------------------------|
| 0   | id de conexión asignado por el servidor        |
| 1   | badge verificado por el servidor              |
| 2   | máximo de palabras de payload por mensaje      |

### `MSG_REFUSE` (servidor -> cliente)

`MR0` = motivo (`REFUSE_BAD_BADGE`, `REFUSE_BAD_REQUEST`, `REFUSE_BAD_PARAM`);
para badge inválido, `MR1` = badge recibido.

### `MSG_DATA` / `MSG_DATA_END` (stream, cualquiera de los dos sentidos)

| MR  | Contenido                                        |
|-----|--------------------------------------------------|
| 0   | offset en palabras dentro del buffer              |
| 1   | palabras de payload en este trozo                 |
| 2   | checksum FNV-1a del trozo                        |
| 3   | checksum total (sólo en `MSG_DATA_END`, si no 0) |
| 4.. | palabras de payload                              |

Payload máximo por trozo: `seL4_MsgMaxLength - 4` = **116 palabras** en esta
configuración (x86_64, `seL4_MsgMaxLength = 120`, `constants.h:55`).

### `MSG_CLOSE` / `MSG_CLOSE_ACK`

Cierre ordenado: el cliente confirma y el servidor responde el ACK.
`MSG_ABORT` (cliente) y `MSG_ERROR` (servidor) cubren caminos de error.

### Secuencia del test

1. Conectar con cap **sin badge** -> `MSG_REFUSE` (badge 0). No se acepta.
2. Conectar con badge `0x11`, subir **300 palabras** (3 trozos: 116+116+68),
   recibir la respuesta transformada, verificar checksum y contenido, cerrar.
3. Conectar con badge `0x22`, subir **7 palabras** (un único
   `MSG_DATA_END`), verificar, cerrar.

---

## 4. APIs y referencias (file:line)

### seL4 / libsel4 (árbol de referencia)

- `seL4_Send` — `kernel/libsel4/include/sel4/syscalls_master.h:27`
- `seL4_Recv` — `kernel/libsel4/include/sel4/syscalls_master.h:51`
- `seL4_Call` — `kernel/libsel4/include/sel4/syscalls_master.h:70`
- `seL4_Reply` — `kernel/libsel4/include/sel4/syscalls_master.h:86`
- `seL4_NBSend` — `kernel/libsel4/include/sel4/syscalls_master.h:100`
- `seL4_ReplyRecv` — `kernel/libsel4/include/sel4/syscalls_master.h:125`
- `seL4_Signal` / `seL4_Wait` (notificaciones) — `.../syscalls_master.h:178` y `:200`
- `seL4_GetMR` / `seL4_SetMR` — `kernel/libsel4/include/sel4/functions.h:45` y `:51`
- `seL4_SetCap` (transferencia de caps) — `kernel/libsel4/include/sel4/functions.h:76`
- `seL4_MsgMaxLength = 120` — `kernel/libsel4/include/sel4/constants.h:55`
- `api_recv` / `api_reply` / `api_reply_recv` (wrappers MCS/non-MCS) —
  `projects/seL4_libs/libsel4utils/include/sel4utils/mcs_api.h:36`, `:54`, `:63`

### Infraestructura de tests

- `helper_thread_t` — `apps/sel4test-tests/src/helpers.h:34`
- `create_helper_thread` — `helpers.h:54`, implementación `helpers.c:334`
- `start_helper` — `helpers.h:87`, implementación `helpers.c:264`
- `wait_for_helper` — `helpers.h:94`, implementación `helpers.c:357`
- `cleanup_helper` — `helpers.h:97`, implementación `helpers.c:315`
- `set_helper_priority` — `helpers.h:69`, implementación `helpers.c:365`
- `get_helper_reply` (cap de reply, útil en MCS) — `helpers.h:102`
- `DEFINE_TEST` — `projects/seL4_libs/libsel4test/include/sel4test/test.h:153`
- `test_assert` / `test_eq` — `.../sel4test/test.h:222` y `:274`

### Tests de referencia

- `linux_personality.c`:
  - `echo_server` (LSOCK0001) — `src/tests/linux_personality.c:93-105`; test en `:107-127`
  - `sp_peer` (LSKTP0001, bidireccional con dos endpoints) — `:137-154`; test en `:156-188`
  - patrón de arranque de helper — `:74-75`
  - copias badged de un endpoint (epoll) — `:230-234`, test `:224-267`
- `endpoints.c`:
  - bouncer con `api_recv` / `api_reply_recv` — `:16-25`
  - `cnode_mint(..., badge)` para derivar un endpoint badged — `:75`
  - `CANCEL_BADGED_SENDS_0001` — `:144`
- `ipc.c`:
  - `send_func` / `call_func` / `wait_func` / `replywait_func` — `:24`, `:52`, `:88`, `:150`
  - harness `test_ipc_pair` — `:275`
  - `IPC0001..IPC0004` (Send/Recv, Call/ReplyRecv, Reply, NBSend) — `:369-390`

### Mapa del propio `tcp_test.c`

| Símbolo | Línea |
|---|---|
| enums de protocolo / estados | 42-74 |
| `tcp_csum_word` / `tcp_csum` / `tcp_transform` / `tcp_csum_xform` | 100-134 |
| `tcp_send_stream` (troceado + checksums) | 155 |
| `tcp_recv_stream` (reensamblado + validación) | 189 |
| `tcp_server_t` | 246 |
| `tcp_serve_connection` (datos + cierre) | 254 |
| `tcp_server_main` (listen/accept) | 296 |
| `tcp_connect` | 358 |
| `tcp_run_refused` | 371 |
| `tcp_run_connection` (cliente completo) | 391 |
| `test_tcp_like` | 458 |
| `DEFINE_TEST(TCP0001, ...)` | 510 |

---

## 5. Integración

1. Copiar `tcp_test.c` a
   `projects/sel4test/apps/sel4test-tests/src/tests/`.
   El `CMakeLists.txt` de `sel4test-tests` hace
   `file(GLOB ... src/tests/*.c ...)` (`apps/sel4test-tests/CMakeLists.txt:18-27`),
   así que no hace falta tocar CMakeLists, pero **sí re-ejecutar CMake**
   (el GLOB se evalúa al configurar; un `ninja` solo no ve el archivo nuevo).
2. Rebuild del árbol (en esta máquina ya existe `build/`):
   `cmake --build build --target sel4test-tests` (o reconfigurar + `ninja`).
3. Correr en QEMU con `build/simulate` (imagen x86_64-pc99 configurada).
4. Filtro del runner de sel4test por nombre `TCP0001` si se quiere correr solo
   este test.

**No se compiló ni se copió nada dentro de `<sel4test-tree>`** (regla
de la tarea); ver sección 7.

---

## 6. Riesgos y limitaciones

- **Sólo kernel non-MCS.** Se usa `seL4_Reply` directo, igual que
  `linux_personality.c`. En un kernel MCS hay que usar `api_recv` /
  `api_reply` con un reply cap (`mcs_api.h:36,54`; `get_helper_reply`,
  `helpers.h:102`). En esta configuración MCS está deshabilitado
  (`build/kernel/gen_config/kernel/gen_config.h:71`).
- **Sin timeouts.** Un error de protocolo podría dejar un hilo bloqueado en
  `Recv`/`Send`. Mitigación: el servidor corta el loop y retorna tras un error;
  si el cliente falló, el test **no** llama `wait_for_helper`, no intenta las
  conexiones siguientes y `cleanup_helper` suspende el hilo
  (`helpers.c:315`). Aun así, un bug que bloquee a ambos lados puede colgar el
  test (no hay timer).
- **CPtrs pasados como palabras.** Es válido porque cliente y servidor
  comparten CSpace (helper thread). Entre procesos hay que transferir los caps
  (`seL4_SetCap` / copia desde el IPC buffer), o el test daría fault por cap
  inválido.
- **`seL4_Reply` exige que `MSG_CONNECT` venga de un `seL4_Call`.** Un cliente
  que use `seL4_Send` haría fault al servidor al intentar responder. Es parte
  del contrato del protocolo.
- **Badge = identidad de cap, no autenticación de usuario.** Cualquiera con una
  copia del endpoint puede hablar; el badge sólo distingue la copia usada.
- **Sin control de flujo real.** El rendezvous bloquea al emisor; no hay
  ventanas ni buffering. Un cliente que no reciba puede bloquear al servidor
  (documentado arriba).
- **Límites.** `MAX_BUF_WORDS = 384`; `MAX_CHUNK_WORDS = 116` depende de
  `seL4_MsgMaxLength` (64 bits). El stack del helper es de 64 KiB
  (`CONFIG_SEL4UTILS_STACK_SIZE = 65536`), holgado para los buffers locales
  (3 KiB en el servidor, 6 KiB en el cliente).
- **Sincronización con `volatile`.** Los contadores `tcp_server_t` se leen desde
  dos hilos sin atomics; se apoya en que el IPC (syscall) ordena las
  operaciones y en que el test es de un solo core
  (`CONFIG_MAX_NUM_NODES = 1`, sin SMP: `gen_config.h:153-154`).
- **Fugas intencionales.** Endpoints y slots se reservan con
  `*_leaky` y no se liberan, igual que en los tests existentes.
- **Warning inherente** `-Wcast-function-type` al registrar tests con
  `DEFINE_TEST` (macro del framework), no es del módulo.

---

## 7. Verificación realizada y confianza

Hecho:

- Lectura de `linux_personality.c` (LSOCK0001/LSKTP0001), `endpoints.c`,
  `ipc.c`, `helpers.h/.c`, `mcs_api.h` y los headers de libsel4.
- **Chequeo de sintaxis fuera del árbol compartido:** se copió el archivo a
  `<work>/tcpcheck/tests/` (junto a `helpers.h`/`test.h`) y se ejecutó
  `gcc -fsyntax-only` con los mismos `FLAGS`/`INCLUDES` que usa el build para
  `linux_personality.c` (extraídos de `build/build.ninja`). Resultado: sin
  warnings propios; sólo quedan warnings preexistentes del header
  `sel4test/test.h` y de la macro `DEFINE_TEST`. No se escribió nada en
  `<sel4test-tree>`.

No hecho:

- No se linkeó ni se ejecutó en QEMU: eso exige integrar el archivo en el árbol
  compartido, prohibido para esta tarea.

**Confianza:**

- Sintaxis/compilación: **alta** (chequeo real con los flags del build).
- Lógica del protocolo y del test: **alta-media**, por revisión contra los
  patrones probados de `linux_personality.c`/`ipc.c`; no ejecutado.
- Portabilidad a MCS u otras configuraciones: **baja** (no soportado de forma
  explícita).

---

## 8. Problemas abiertos

1. **Integrar y correr `TCP0001` en sel4test** (requiere permiso para tocar el
   árbol compartido y luego `build/simulate`).
2. **Adaptación MCS** si se quiere soportar `CONFIG_KERNEL_MCS`: usar
   `api_recv`/`api_reply` y reply caps en cliente y servidor.
3. **`accept` devolviendo un cap** en lugar de un id: transferir un endpoint
   badged por conexión con `seL4_SetCap` y copiarlo a CSpace en el cliente;
   más realista para un servidor multi-proceso.
4. **Backpressure/timeout:** si se busca robustez ante pares que no reciben,
   habría que agregar un timer (notification + TCB timeout endpoint) o
   mensajes `NBSend` con reintento.
