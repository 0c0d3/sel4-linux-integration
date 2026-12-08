# Notas: driver ATA/IDE en modo PIO para userspace seL4 (x86_64 / pc99)

Alcance: investigación y driver/test hechos leyendo el árbol compilado de
seL4test en `<sel4test-tree>` (sin modificarlo). Entregables en
`<build-work>/agents/ata/`:

- `ata_test.c` — test con `DEFINE_TEST` que implementa un driver ATA/IDE PIO
  mínimo (IDENTIFY DEVICE + READ SECTORS del LBA 0) usando sólo capacidades
  de I/O port.
- `NOTES.md` — este documento.

Salvo aclaración, las referencias `archivo:línea` son relativas a
`<sel4test-tree>/`.

## 1. Plataforma y entorno

- x86_64, plataforma pc99 (`build/kernel/gen_config/kernel/gen_config.h`).
- Canal IDE primario del PIIX3: bloque de comandos en `0x1F0-0x1F7` y bloque
  de control en `0x3F6-0x3F7` (el test pide sólo `0x3F6`, que es el
  alt-status/device-control que realmente usa).
- La invocación de QEMU usada en este entorno **no adjunta ningún disco**:
  `<build-work>/sel4-run10.log:1` no tiene `-drive`/`-hda`. Por eso el
  camino esperado acá es "no hay disco" y el test debe pasar igual.
- Consola serial en COM1 (`0x3F8-0x3FF`):
  `projects/util_libs/libplatsupport/plat_include/pc99/platsupport/plat/serial.h:12,17`.

## 2. Capacidades de I/O port

### Rangos pedidos

| Uso | Rango | Cap |
|---|---|---|
| Registros ATA (datos, error, seccount, LBA, drive, status/command) | `0x1F0-0x1F7` | `cmd` |
| Alt status (lectura) / device control (escritura) | `0x3F6` | `ctrl` |

No se pide `0x3F7` (drive address register) para no pedir privilegios de más.

### Cómo se obtienen

Mismo patrón que `pci_personality.c`:

1. `vka_cspace_alloc_path()` reserva un slot de CSpace
   (`ata_test.c:168-178`).
2. `simple_get_IOPort_cap(&env->simple, start, end, ...)`.
3. Si devuelve `seL4_RangeError`, se reintenta con el RPC protobuf
   `RpcMessage_ioport_tag` contra `env->rpc_client` (`ata_test.c:193-216`).

En este árbol el paso 2 sólo autoriza COM1:

- `projects/sel4test/apps/sel4test-tests/src/arch/x86/arch.c:18-42`
  (`get_IOPort_cap`), con el chequeo de rango en `:23-26`;
- el mismo `simple_get_IOPort_cap` del driver llega a
  `seL4_X86_IOPortControl_Issue` vía
  `projects/sel4_projects_libs/libsel4rpc/src/server.c:58-83`
  (handler) y `:157-158` (dispatch).

El mensaje RPC es `IOPortMessage { start, end }`:
`projects/sel4_projects_libs/libsel4rpc/rpc.proto:58-61` (miembro del union
en `:78`).

Del lado del kernel, `IOPortControl_Issue` valida el rango y lo marca en un
bitmap global: `kernel/src/arch/x86/object/ioport.c:33-50`
(`ensurePortOperationAllowed`), `:57-88` (`isIOPortRangeFree`), `:90-101`
(`invokeX86PortControl`) y `:103-167` (decode). Consecuencia: los puertos
`0x1F0-0x1F7` y `0x3F6` se pueden emitir si nadie los tomó antes (en este
entorno sólo se emitió COM1).

Al final del test las caps se borran y los slots se liberan
(`ata_test.c:573-577`).

## 3. API de libsel4 usada

Definiciones generadas en `build/libsel4/include/interfaces/sel4_client.h`:

- structs de retorno: `seL4_X86_IOPort_In8/In16/In32` en `:91-107`;
- `seL4_X86_IOPort_In8()` en `:1345`;
- `seL4_X86_IOPort_In16()` en `:1402`;
- `seL4_X86_IOPort_Out8()` en `:1518`;
- `seL4_X86_IOPort_Out16()` en `:1571` (no se usa: para PIO de lectura
  alcanza con `In16` del registro de datos y `In8/Out8` para los registros
  de control).

Wrappers del test: `ata_read8`/`ata_write8`/`ata_read16`
(`ata_test.c:128-145`).

## 4. Protocolo implementado

En `ata_test.c`:

1. **Selección de unidad**: master del canal primario (`0xA0`) en
   `0x1F6` + 400 ns de espera leyendo 4 veces el alt status
   (`ata_delay_400ns`, `:228-240`).
2. **Polling de estado**: `ata_wait_not_busy` (`:255-274`) y
   `ata_wait_drq` (`:276-314`). Se interpreta `BSY`, `DRQ`, `ERR`, `DF`.
3. **IDENTIFY DEVICE (0xEC)** (`ata_identify_device`, `:316-376`):
   - se ponen a cero seccount y LBA low/mid/high, se escribe el comando;
   - se espera DRQ o error;
   - se leen 256 palabras de 16 bits del puerto de datos.
4. **Parseo** (`test_ata_pio`, `:497-529`):
   - modelo: palabras 27-46, 20 palabras = 40 caracteres máximo
     (`ata_words_to_string`, `:437-462`, recorta espacios y sanea
     no-imprimibles);
   - geometría CHS: cilindros palabra 1, cabezas palabra 3, sectores/pista
     palabra 6;
   - capacidad LBA28: palabras 60-61 si la palabra 49 tiene el bit 9 (LBA);
   - se informa también LBA48 (palabra 83 bit 10) sólo a título
     informativo.
5. **READ SECTORS (0x20) por LBA28** (`ata_read_sector_pio`, `:378-435`):
   sólo si el disco está presente y reporta capacidad LBA > 0. Se lee el
   LBA 0 y se verifica que los bytes 510/511 del sector sean `0x55 0xAA`
   (firma MBR) en `:551-571`.

## 5. Ausencia de disco y timeouts (nunca se cuelga)

En esta VM no hay disco IDE conectado, así que este es el camino importante.
La ausencia se detecta de tres formas:

- status `0xFF` (bus flotante en hardware real) o `0x00` (lo que devuelve
  QEMU sin unidad): `ata_status_is_absent`, `ata_test.c:242-246`;
- tras el comando, una unidad que nunca reacciona deja el status estable sin
  `BSY/DRQ/ERR`; tras `ATA_STAGNANT_LIMIT` (1024) polls se corta como
  ausente (`ata_test.c:276-314`);
- tope global de `ATA_POLL_LIMIT` (50000 iteraciones) en cada bucle
  (`ata_test.c:81-89`).

Los casos `ATA_NO_DEVICE`, `ATA_DEVICE_ERROR` (p. ej. un ATAPI que rechaza
IDENTIFY), `ATA_TIMEOUT` se informan por consola y **se aceptan** como
resultado válido (`ata_test.c:531-543`). Sólo un error de invocación seL4
sobre las caps (`ATA_IO_ERROR`) se reporta como fallo (`:544-548`).

Si hay disco presente:

- sin capacidad LBA utilizable: se informa y no se lee (`:551-554`);
- con capacidad: READ SECTORS debe funcionar y la firma MBR debe estar
  (`test_check` en `:556-569`). Un disco adjunto sin MBR, o un error de
  lectura, **fallan** el test a propósito (es lo pedido: verificar la
  firma).

## 6. Integración

- Copiar `ata_test.c` a
  `projects/sel4test/apps/sel4test-tests/src/tests/`. No hace falta tocar
  el CMake: `projects/sel4test/apps/sel4test-tests/CMakeLists.txt:18-26`
  globbea `src/tests/*.c`.
- Recompilar el árbol y correr seL4test como siempre.
- Sin disco: el test imprime la ausencia y pasa.
- Con disco en QEMU (opcional), agregar al comando de
  `<build-work>/sel4-run10.log:1`, por ejemplo:
  `-drive file=/ruta/disk.img,format=raw,if=ide`
  (o `-hda /ruta/disk.img`). Para que el test pase además de la firma MBR,
  la imagen debe tener un MBR válido (`0x55AA` en el byte 510/511); una
  imagen ext2/raw sin MBR hará fallar la verificación, que es el
  comportamiento documentado.

## 7. Verificación de sintaxis

Se compiló sólo sintaxis con las FLAGS/INCLUDES reales del target
`sel4test-tests` (`build/build.ninja:5895-5900`), copiando antes
`helpers.h` y `test.h` a una jerarquía temporal para que resuelva el
`#include "../helpers.h"`:

```
gcc -fsyntax-only \
  -m64 -D__KERNEL_64__ -march=nehalem -g -std=gnu11 -nostdinc -fno-pic \
  -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables \
  -ftls-model=local-exec -mtls-direct-seg-refs \
  <INCLUDES del build.ninja> ata_test.c
```

Resultado: `SYNTAX OK`, sin warnings propios (también con `-Wall -Wextra`;
los únicos warnings vienen de `libsel4test/include/sel4test/test.h`).

## 8. Riesgos y limitaciones

- **No ejecutado en la VM**: el árbol de trabajo no se puede modificar y no
  hay disco IDE en la invocación actual de QEMU, así que la lógica se
  verificó por revisión y sintaxis, no corriéndola.
- **Heurística `status == 0x00`**: una unidad real que devuelva `0x00`
  transitoriamente (p. ej. spin-up) se clasificaría como ausente; el test
  pasaría sin probar el disco. Es deliberadamente conservador para no
  colgarse.
- **Errores de IDENTIFY se aceptan como ausencia**: un disco ATA realmente
  roto (o un ATAPI) no hace fallar el test. Es lo pedido para esta VM, pero
  baja la sensibilidad del test.
- **Disco sin MBR**: si se adjunta una imagen con capacidad pero sin firma
  `0x55AA`, el test falla (por diseño).
- **LBA48 no implementado**: se usa LBA28; suficiente para el LBA 0 y
  discos <= 128 GiB, pero no cubre direcciones más allá.
- **AHCI/q35**: si se cambiara la máquina a AHCI, los puertos IDE legacy
  podrían no existir; el test pasaría por ausencia sin probar el disco.
- **Polling acotado**: el peor caso (unidad que queda BSY para siempre)
  consume hasta 50000 invocaciones de IOPort, cada una un syscall IPC;
  puede tardar segundos. El camino normal de ausencia corta mucho antes.
- **nIEN**: se desactivan las interrupciones de la unidad en `0x3F6`
  durante el test y se restauran al final (`ata_test.c:488-490,573-574`);
  afecta a ambas unidades del canal mientras dura.
- **Geometría CHS obsoleta**: las palabras 1/3/6 son legacy y algunos
  dispositivos las reportan en cero (sólo se imprimen).

## 9. Problemas abiertos

- No se probó contra un disco real/adjunto en QEMU. Sería conveniente
  correrlo una vez con `-hda` y una imagen con MBR para validar el camino
  de lectura completo.
- La integración definitiva depende de que `get_IOPort_cap` de `arch.c` se
  generalice (hoy sólo COM1); mientras tanto se usa el fallback RPC.
- El driver no maneja IRQ 14/15 ni DMA (fuera del alcance: PIO por
  polling).

## 10. Confianza

- Compilación/sintaxis con flags reales: **alta**.
- Camino "sin disco" (el de esta VM): **alta** por revisión; no ejecutado.
- Camino "disco presente + MBR": **media**; protocolo ATA estándar pero no
  ejecutado en esta VM.
