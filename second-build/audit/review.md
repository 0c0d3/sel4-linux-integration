# Revisión de tests de personalidad Linux (seL4)

**Alcance:** `linux_personality.c`, `vfs_personality.c`, `epoll_personality.c`,
`shm_personality.c`, `tcp_personality.c`, `exec_personality.c`
(`sel4test-tests/src/tests/`).

**Método:** lectura estática de los 6 archivos y de los helpers usados
(`helpers.c/h`, `sel4test/test.h`, `vspace.h`, `vka/object.h`, `vka/capops.h`,
`sel4utils/elf.h`, `sel4utils/process.c`). No se modificó ningún archivo fuente ni
se compiló.

**Resultado:** 20 hallazgos (tope permitido) — **2 ALTA, 5 MEDIA, 13 BAJA**.

> Contexto importante: `test_eq()` sólo *reporta* el error y **no aborta** el test
> (`_test_error`), mientras que `test_assert()` sí retorna de inmediato. Varios
> hallazgos surgen de usar `test_eq` para validar un recurso que después se usa
> igual.

## Los 3 más importantes

1. **tcp_personality.c:409-421 (ALTA)** — el cliente hace `seL4_Send(c2s, MSG_ABORT)`
   en los caminos de error del accept; si el servidor rechazó la conexión nadie
   recibe en `c2s` y el hilo de test queda bloqueado para siempre: la suite se
   cuelga en vez de fallar.
2. **tcp_personality.c:261-269 y 424 (ALTA)** — deadlock mutuo cuando el servidor
   rechaza el stream: el servidor manda `MSG_ERROR` por `s2c` mientras el cliente
   sigue bloqueado enviando chunks por `c2s`.
3. **tcp_personality.c:474-476 (MEDIA)** — `vka_cspace_alloc_path`/`vka_cnode_mint`
   se validan con `test_eq` (no aborta); si fallan, `badged[i]` queda sin
   inicializar y se usa como cap de listen (badge inválido → rechazo → se combina
   con el hallazgo 1 y cuelga).

## Tabla de hallazgos

| # | Archivo:línea | Severidad | Descripción | Fix propuesto |
|---|---------------|-----------|-------------|----------------|
| 1 | tcp_personality.c:409-421 | ALTA | En `tcp_run_connection`, si el accept no llega como `MSG_ACCEPT`, la longitud es < 3 o el badge no coincide, se ejecuta `seL4_Send(c2s, MSG_ABORT)`. Si el servidor rechazó la conexión nunca hace `Recv` sobre `c2s`, así que el Send (bloqueante) cuelga al hilo principal para siempre; no hay timeout. | No enviar ABORT cuando la conexión no fue aceptada: retornar el error. Si se quiere notificar, usar `seL4_NBSend` (no bloquea) o un endpoint de control que el servidor siempre atienda. |
| 2 | tcp_personality.c:261-269 y 424 | ALTA | Si `tcp_recv_stream` del servidor falla (protocolo/checksum), el servidor hace `seL4_Send(s2c, MSG_ERROR)` mientras el cliente todavía está en `tcp_send_stream` bloqueado en `seL4_Send` sobre `c2s`: ninguno de los dos puede progresar y el hilo de test queda colgado. | Que el servidor drene `c2s` hasta el final del stream antes de responder el error, o que el cliente consulte `s2c` con `seL4_NBRecv`/poll entre chunk y chunk y aborte el envío si ve el error. |
| 3 | tcp_personality.c:474-476 | MEDIA | `vka_cspace_alloc_path`/`vka_cnode_mint` se verifican con `test_eq`, que no aborta. Si fallan, `badged[i]` (declarado sin inicializar) se usa después como cap de listen: badge incorrecto, conexión rechazada y, por el hallazgo 1, cuelgue. | Usar `test_assert`, o `if (error) { test_check(false); return ...; }` antes de usar `badged[i]`. |
| 4 | linux_personality.c:230-234 y epoll_personality.c:230-234 | MEDIA | Mismo patrón que 3: `vka_cspace_alloc_path`/`vka_cnode_mint` validados con `test_eq` no abortante; en fallo se usa un `cspacepath_t` sin inicializar (mint sobre basura y luego `start_helper` con `badged[0].capPtr` basura). | Chequear el retorno y abortar el sub-test con `test_assert` (o retornar FAILURE) antes de usar los caps. |
| 5 | linux_personality.c:71-72, 110, 163-164, 226 | MEDIA | Se ignora el retorno de `vka_alloc_notification_leaky`/`vka_alloc_endpoint_leaky` (marcadas `WARN_UNUSED_RESULT`): en fallo devuelven 0 y ese cap nulo se pasa a `seL4_Signal`/`seL4_Wait`/`seL4_Recv`/`seL4_Call`, provocando un fault en vez de un fallo limpio del test. | Chequear `!= 0` con `test_assert` antes de usar cada cap. |
| 6 | exec_personality.c:152-158 | MEDIA | El entry point cargado se compara con `test_eq` (no aborta) y luego se hace `thread.process.entry_point = entry; sel4utils_spawn_process(...)`: si el loader devolvió otra dirección, el proceso se lanza igual en una entrada no validada (crash o hang). | Usar `test_assert` o envolver el spawn en `if ((uintptr_t)entry == (uintptr_t)EXEC_PAYLOAD_ENTRY)`. |
| 7 | exec_personality.c:142-151 | MEDIA | Si falla `exec_prepare_process`, `sel4utils_copy_path_to_process` o `exec_load_payload`, `test_assert` retorna FAILURE sin `cleanup_helper`: se fugan el proceso (CSpace/VSpace/TCB), el endpoint y las páginas ya mapeadas del ELF. | Ir a una etiqueta de cleanup común antes de retornar. |
| 8 | vfs_personality.c:333-335 y 391-393 | BAJA | `count == 0` retorna 0 antes de validar tipo/dirección del fd: `vfs_write(read_end, buf, 0)` y `vfs_read(write_end, buf, 0)` devuelven 0 en vez de `VFS_EBADF`. Además el NULL se valida antes que la dirección, así que `vfs_read(write_end, NULL, 1)` da `EFAULT` en vez de `EBADF`. El test no cubre 0 bytes. | Validar tipo/dirección primero y agregar los casos de 0 bytes al test. |
| 9 | tcp_personality.c:279-286 y 430-443 | BAJA | Si el cliente retorna por error después de enviar el stream (checksum/datos), nunca manda CLOSE; el servidor queda bloqueado en `seL4_Recv(c2s)` hasta que `cleanup_helper` lo suspenda. | Enviar CLOSE (o ABORT con `NBSend`) en todos los caminos de salida del cliente. |
| 10 | tcp_personality.c:314-330 | BAJA | El servidor acepta cualquier `session != 0`; no la vincula al badge ya verificado, así que un cliente puede anunciar la sesión de otro. | Validar `session == TCP_SESSION_BASE + badge`. |
| 11 | tcp_personality.c:155-183 | BAJA | `tcp_send_stream` con `n == 0` no envía nada y el receptor de `tcp_recv_stream` se bloquearía para siempre; la API no tiene guarda. | Rechazar `n == 0` o enviar un `MSG_DATA_END` vacío que el receptor acepte. |
| 12 | epoll_personality.c:55-66 y 79-93 | BAJA | `epoll_route` borra el cap anterior antes de mintear: si el mint falla, el slot queda vacío y un `epoll_fire`/`epoll_route` posterior opera sobre un cap muerto. Los caminos de error de `epoll_setup` tampoco liberan notificaciones ni slots ya asignados. | Mintear en un slot temporal, borrar el viejo y mover; agregar limpieza en los errores de setup. |
| 13 | epoll_personality.c:97-132 | BAJA | `epoll_add`/`epoll_del`/`epoll_fire` no validan `id < EPOLL_MAX_SOURCES`: acceso fuera de rango a `source_ntfn[]`/`route[]` y shift UB en `SOURCE_BADGE(id)` si `id >=` bits de palabra. | Chequear el rango y retornar error. |
| 14 | epoll_personality.c:112-139 | BAJA | `epoll_del` limpia `ep->ready` pero no los bits pendientes en la notificación; si el evento ya estaba pendiente en `ep_ntfn`, al re-agregar la fuente se reporta como evento nuevo. | Drenar la notificación (`seL4_Poll`) en del/add o recordar los bits pendientes por fuente. |
| 15 | vfs_personality.c:452-461 | BAJA | `vfs_close` no verifica `pipe->in_use` antes de decrementar `readers`/`writers`: si fd y backend se desincronizan los contadores pueden quedar negativos y el pipe nunca se destruye (o se destruye dos veces). | Chequear `in_use` y clampear a 0 antes de decrementar. |
| 16 | vfs_personality.c:702-708 | BAJA | El comentario dice "then recover" pero no se verifica que `vfs_open_memfile` vuelva a funcionar tras `vfs_close(mfd2)`. Faltan además casos: agotar `VFS_MAX_FDS`, operaciones de 0 bytes, `vfs_pipe_wait_caps` con salidas NULL o con fd de memfile. | Assertar un open exitoso después del close y agregar esos casos. |
| 17 | linux_personality.c:38 | BAJA | `vspace_unmap_pages(..., NULL)` equivale a `VSPACE_PRESERVE`: se desmapea pero no se liberan el frame ni su cslot (fuga no documentada, a diferencia de shm_personality.c:137-142). | Pasar `&env->vka` o documentar que la preservación es intencional. |
| 18 | linux_personality.c:53-61 y 78 | BAJA | `pipe.buf` se comparte entre hilos sin `volatile` ni barrera: el helper hace `strlen` sobre el buffer mientras el hilo principal lo escribe. Es una data race (UB en C11) y en SMP podría leerse el buffer antes del `strcpy`. | Pasar la longitud como argumento o sincronizar con la notificación (escribir el buffer sólo antes del signal). |
| 19 | exec_personality.c:108-117 | BAJA | Los `memcpy` a `image + EXEC_PAYLOAD_*_OFFSET` no verifican `offset + 8 <= EXEC_PAYLOAD_LEN`; hoy (4098/4113 < 4648) es válido, pero regenerar el payload puede desbordar el heap. | `_Static_assert` en compile time o chequeo en runtime. |
| 20 | shm_personality.c:113-115 | BAJA | Si `vspace_share_mem` falla, `test_assert` retorna FAILURE sin `cleanup_helper` del proceso hijo; el proceso y el frame quedan fugados. | Llamar `cleanup_helper` (y desmapear) antes de retornar. |

## Notas

- No se encontraron errores de lógica en el camino feliz de los 6 tests: las
  expectativas aritméticas de `vfs_personality.c` (ring de 128 bytes, offsets,
  EOF/ENOSPC), los badges de `epoll_personality.c`, el layout compartido de
  `shm_personality.c` y los checksums de `tcp_personality.c` son consistentes
  entre emisor y receptor.
- Las fugas "por diseño" de la suite (`vka_alloc_*_leaky`, `VSPACE_PRESERVE`
  documentado en `shm_personality.c`) no se contaron como hallazgos, salvo cuando
  no están documentadas o se producen en caminos de error.
- La mayoría de los hallazgos se concentran en manejo de errores: los tests
  asumen que las operaciones siempre salen bien y, cuando no, o se cuelgan
  (tcp) o siguen usando recursos inválidos.
