# Netstack userspace mínimo (Ethernet/ARP/IPv4/UDP) para seL4test

## Archivos

| Archivo | Rol |
| --- | --- |
| `netstack_test.c` | Stack + test `DEFINE_TEST(NET0001, ...)`. Es el archivo que se copia al suite. |
| `host_runner.c` | Runner de host (glibc + ASan/UBSan) que ejecuta la lógica del test sin QEMU. No es parte del suite. |
| `host_shim/assert.h` | Shim sólo para el build de host: evita el choque entre `assert.h` de glibc y `sel4/assert.h`. |

Ubicación prevista del test dentro del árbol:
`projects/sel4test/apps/sel4test-tests/src/tests/netstack.c` (CMake hace GLOB de los `.c` de `src/tests`).

## Diseño

Todo vive en una unidad de compilación sin hardware ni syscalls. El stack se
organiza en capas y cada una valida longitudes antes de tocar contenido:

1. **Byte order.** La red es big-endian y el host x86-64 es little-endian.
   Nunca se castea memoria a `uint16_t`/`uint32_t` (alineación y aliasing):
   `ns_be16_load/ns_be32_load`, `ns_be16_store/ns_be32_store`, y variantes
   `le16/le32` para probar explícitamente ambos órdenes.
2. **Checksums RFC 1071.** `ns_sum16` + `ns_fold`; `ns_csum16` para insertar el
   checksum IPv4; `ns_udp_sum` con pseudo-header (src, dst, 0, proto=17,
   longitud UDP); `ns_ipv4_csum_ok` y `ns_udp_csum_ok` para validar. En IPv4,
   checksum UDP 0 significa "no calculado" (RFC 768) y se acepta.
3. **Parsing por slices.** `ns_slice_t {data, len}`; los parsers reciben el
   slice y una salida. Reglas:
   - Ethernet: `len >= 14`.
   - ARP: `len >= 28`, `htype == 1`, `ptype == 0x0800`, `hlen == 6`,
     `plen == 4`, operación 1 o 2.
   - IPv4: `len >= 20`, versión 4, `ihl >= 5`, `ihl*4 <= len`,
     `total_len >= ihl*4`, `total_len <= len`, y recién entonces checksum.
   - UDP: proto 17, no fragmentado (`flags_frag & 0x3fff == 0`),
     `payload >= 8`, `8 <= udp_len <= payload IPv4`, y luego checksum.
   - Ethertype desconocido: `NS_ERR_ETHERTYPE`. IPv4 con proto distinto de
     UDP se parsea como IPv4 sin UDP.
4. **Construcción.** `ns_eth_build`, `ns_arp_build`, `ns_ipv4_build`,
   `ns_udp_build`, `ns_arp_frame_build`, `ns_udp_frame_build`. Todos chequean
   capacidad y overflow de longitudes de 16 bits; usan `memmove` porque el
   payload puede estar ya en su lugar final. El checksum IPv4/UDP se calcula al
   final, con el campo en cero.
5. **Loopback ("cable").** `ns_wire_t` es un único frame en tránsito con
   `ns_wire_send`/`ns_wire_recv`: modela el DMA TX del emisor y el RX del
   receptor entre dos buffers. `ns_ctx_t` es un stack mínimo con MAC/IP,
   contadores y un buffer `tx`: `ns_stack_rx` parsea, cuenta, y si llega un ARP
   request para su IP deja la ARP reply armada en `tx`.
6. **Test.** `test_netstack` cubre:
   - vectores de endianness y el vector clásico de checksum RFC 1071
     (`00 01 f2 03 f4 f5 f6 f7` => `0x220d`);
   - ARP request con bytes exactos (42 bytes, comparados con un literal) y
     parsing de todos sus campos;
   - IPv4/UDP sintético: src/dst, puertos, longitud, payload, checksum IPv4 y
     UDP;
   - errores: Ethernet/ARP/IPv4/UDP truncados, `ihl < 5`, `ihl*4 > len`,
     `total_len < hlen`, `total_len > buffer`, checksum IPv4 y UDP inválidos,
     `udp_len < 8`, `udp_len > payload`, ethertype desconocido, versión
     distinta de 4, IPv4 fragmentado, ARP con `hlen` inválido u operación
     desconocida;
   - barrido de todos los prefijos truncados y mutación de cada byte con XOR
     (robustez), con canarios alrededor de los buffers de entrada y de la
     estructura de salida;
   - loopback completo: ARP request -> stack B -> ARP reply -> validación en A;
     UDP ping -> B -> echo con payload invertido, puertos e IPs cambiados ->
     validación en A;
   - devuelve `sel4test_get_result()`.

## Integración con el driver NIC

El test no toca hardware; el punto de unión está pensado así:

- El driver (userspace, p. ej. un servidor e1000/virtio) es dueño del MMIO y
  de los anillos DMA. Mapea las frames con `vspace_reserve_range` /
  `vspace_map_pages` en su VSpace y las publica en una cola compartida.
- El stack consume frames con `ns_net_parse` (o `ns_stack_rx` si se usa el
  contexto de ejemplo). `ns_packet_t` es una vista: los slices apuntan al
  buffer original, no se copia el payload.
- La salida (`ctx->tx` o los builders) se entrega al driver para que la copie
  a un descriptor TX y dispare la transmisión.
- El aviso de RX sería una `seL4_Notification` badged por el IRQ handler (o un
  endpoint como en `tcp_personality.c`, donde el badge identifica al
  remitente). El driver ackea la IRQ con `seL4_IRQHandler_Ack` y notifica.
- Para múltiples clientes/flow demux se puede reutilizar el patrón de
  `tcp_personality.c`: endpoint de escucha + badges por cliente y un par de
  endpoints por conexión.
- Si el dispositivo hace DMA, hacen falta barreras/coherencia de cache y
  páginas no cacheables según la plataforma; eso queda fuera de este test.

## Verificación realizada

1. **Sintaxis/compilación con flags reales del suite** (x86_64, pc99,
   `-nostdinc`, includes de musllibc). Los `FLAGS`/`INCLUDES` se extrajeron de
   `build/build.ninja` de la regla de `tcp_personality.c.obj`:

   ```
   gcc -fsyntax-only -m64 -D__KERNEL_64__ -march=nehalem -g -std=gnu11 -nostdinc \
       -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables \
       -ftls-model=local-exec -mtls-direct-seg-refs <INCLUDES> netstack_test.c
   ```

   Resultado: `SYNTAX_OK`. También compila a objeto (`gcc -c`).

2. **Ejecución en host con ASan/UBSan** (`host_runner.c`): el test completo
   corre fuera de QEMU y termina con `rc=0 result=SUCCESS`, sin reportes de
   AddressSanitizer ni UndefinedBehaviorSanitizer.

No se modificó nada dentro de `<sel4test-tree>`.

## Riesgos y limitaciones

- **Sin driver real:** no se ejerció MMIO, DMA, IRQ ni concurrencia. La parte
  "NIC" es un buffer en memoria.
- **Sin TCP/ARP cache/IPv6/VLAN:** el stack es un subconjunto deliberado.
  ARP sólo responde; no mantiene tabla. IPv4 no reensambla fragmentos (UDP los
  rechaza) ni interpreta opciones (se aceptan por `ihl > 5` para el checksum,
  pero no se procesan).
- **Checksum offload:** no modelado; si el NIC lo hace, el stack debe saber
  cuándo confiar en el campo.
- **Cero copias:** los slices apuntan al buffer de entrada; quien los use debe
  mantenerlo vivo mientras procesa.
- **Concurrencia:** `ns_ctx_t` no es thread-safe; un servidor real necesita
  locks/notificaciones (ver `tcp_personality.c`).
- **Integración en el suite:** el archivo hay que copiarlo al árbol (prohibido
  en esta tarea) para que CMake lo compile y QEMU lo corra.

## Confianza

- **Parsing/construcción de paquetes y checksums: alta.** Lógica pura,
  compilada con los flags reales y ejecutada con ASan/UBSan, con barridos de
  truncamiento y mutación.
- **Integración como test de sel4test: media-alta.** Usa sólo
  `<sel4test/test.h>` y `DEFINE_TEST`; compila contra los includes reales, pero
  no se linkeó ni ejecutó dentro de QEMU en esta tarea.
- **Integración con un driver NIC real: baja/media.** El diseño y los puntos
  de unión están descritos, pero no hay hardware ni driver implementado.
