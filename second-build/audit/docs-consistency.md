# Auditoría de consistencia documental

- Fecha: 2026-12-08
- Repo: `sel4-linux-integration`
- Alcance revisado: `README.md`, `BUILD.md`, `TESIS.md`, `first-build/README.md`, `first-build/MANIFEST.txt`, `second-build/README.md`.
- Corroboración adicional (fuera de la lista pero origen de los números 146/61 y del comando QEMU): `second-build/MANIFEST.txt`, `second-build/scripts/run-qemu.sh`, `evidence/sel4-suite.log`, `evidence/sel4-suite-coldboot2.log`, `second-build/src/**`.
- No se modificó ningún documento; este archivo es el único agregado.

## Método

1. Lectura completa de los documentos del alcance.
2. `sha256sum` + `stat` sobre `first-build/kernel-x86_64-pc99` y `first-build/sel4test-driver-image-x86_64-pc99`.
3. `grep "tests passed"` en los dos logs de evidencia.
4. `diff -rq first-build/src second-build/src` para contrastar "What's new in this build (vs first-build)".
5. `wc -l` y `diff` sobre `payload.S`; `grep DEFINE_TEST` en los tests nuevos.
6. `find` de artefactos y scripts en `second-build/`; `grep` de los símbolos de configuración afirmados (`MODULE_SIG_FORCE`, `lockdown`, "373 syscall gates").
7. `diff` de `config/` entre `first-build` y `second-build`; `grep` de `repo init` en los scripts de build.

## Resumen

**31 inconsistencias: 8 altas, 16 medias, 7 bajas.**

El resultado con evidencia real sigue siendo el del first-build: **144 tests pasados, 59 deshabilitados** (`evidence/sel4-suite.log:1625` y `evidence/sel4-suite-coldboot2.log:1625`). El segundo build no tiene log ni artefactos propios; sus afirmaciones de 146/61 y de fixes aplicados no están respaldadas por el árbol.

## Tabla de inconsistencias

### Severidad alta

| ID | Archivo:línea | Qué dice | Qué debería decir / realidad | Severidad |
|---|---|---|---|---|
| A01 | `second-build/MANIFEST.txt:8` (vs `second-build/README.md:57`, `:82`) | `146 passed, 61 disabled` | `144 passed, 59 disabled`, único resultado con evidencia (`evidence/sel4-suite.log:1625`, `evidence/sel4-suite-coldboot2.log:1625`). Además 146+61=207 vs 144+59=203 implica 4 tests nuevos totales, no 2. | Alta |
| A02 | `second-build/README.md:46` y `second-build/MANIFEST.txt:8` | "These 3 tests..." / "with 2 new personality tests" | El árbol agrega 6 `DEFINE_TEST` de personalidad habilitados respecto de first-build: `openat_personality.c` (1), `write_personality.c` (1), `close_personality.c` (4). `netstack_personality_base.c` no define ninguno. | Alta |
| A03 | `second-build/MANIFEST.txt:10-11` | Artefactos `kernel-x86_64-pc99` y `sel4test-driver-image-x86_64-pc99` con tamaños y SHA-256 idénticos a first-build | `second-build/` no contiene ninguno de los dos binarios, y si el build hubiera cambiado el código los hashes no podrían ser idénticos a first-build. Quitar las entradas o publicar artefactos y hashes reales. | Alta |
| A04 | `second-build/README.md:48-55` | "Quick run (no build needed)" y "Boots the second-build image in QEMU" | No hay imagen en `second-build/`; `second-build/scripts/run-qemu.sh:8-10` apunta a `kernel-x86_64-pc99` y `sel4test-driver-image-x86_64-pc99`, que no existen. Decir que primero hay que construir. | Alta |
| A05 | `second-build/README.md:77-87` | "Verified result: Two cold boots of the VM produced identical results" | Las dos cold boots citadas son de first-build (`../evidence/*.log`); `second-build/logs/` está vacío y no hay log del segundo build. Decir "no verificado" o adjuntar el log real. | Alta |
| A06 | `second-build/README.md:10` | "`payload.S` line 42: `phys_addr = r0 & ~0xFFF` instead of `phys_addr = r0`" | `second-build/src/exec-payload/payload.S` tiene 27 líneas (la línea 42 no existe), no calcula `phys_addr` y es idéntico a first-build. Eliminar o corregir la afirmación. | Alta |
| A07 | `second-build/README.md:18`, `:35` | "Kconfig entries", "all 373 syscall gates enabled", `MODULE_SIG_FORCE=y`, `lockdown=confidentiality` | `kernel-gen_config.h` solo agrega 3 defines respecto de first-build: `CONFIG_PERSONALITY_LINUX y`, `STACK_PROTECTOR_AROUND y`, `USERCOPY_BOUNDS_CHECK y`. No hay 373 syscall gates, ni `MODULE_SIG_FORCE`, ni `lockdown` en el árbol, ni archivos Kconfig. | Alta |
| A08 | `second-build/README.md:44`, `:46` | `netstack_personality_base.c` como uno de los "3 tests" que dan primitivas de socket | No tiene `DEFINE_TEST`. Además usa `sock_fd` sin declarar (solo existe como miembro de `struct netstack_state`) y `socketpair`/`AF_UNIX`/`SOCK_STREAM`/`close`/`write`/`read` sin headers, por lo que no compila tal como está. No es un test y bloquea un build que copie `src/tests/*.c`. | Alta |

### Severidad media

| ID | Archivo:línea | Qué dice | Qué debería decir / realidad | Severidad |
|---|---|---|---|---|
| M01 | `second-build/README.md:24` | "added `pci_read_config_word` error check" | No existe `pci_read_config_word`; el archivo usa `pci_read_config32` y no tiene un error check nuevo (es idéntico a first-build salvo un comentario). La reconciliación con `/tmp/opencode/sel4/work` sí coincide hoy, pero no es un "error check". | Media |
| M02 | `second-build/README.md:9`, `:26` | "Added missing `irq_ack` validation" | No hay símbolo `irq_ack`; el código usa `seL4_IRQHandler_Ack` y `irq_personality.c` es idéntico a first-build. | Media |
| M03 | `second-build/README.md:12`, `:26` | "Added missing `IRQHandler` cleanup" y "fixed race condition between `IRQAck` and `BadgeSend`" | `irq_personality.c` es idéntico a first-build; no hay cleanup ni fix de carrera verificable con diff. | Media |
| M04 | `second-build/README.md:11`, `:28-29` | Fixes en `fb_personality.c` y `vfs_personality.c` | Ambos archivos son idénticos a first-build. | Media |
| M05 | `second-build/README.md:13`, `:30` | "`scheduler.c`: corrected `slice_count` overflow... added `SCHED_YIELD` via badge Send" | `scheduler.c` es un archivo stock de seL4test (cabecera Data61); no contiene `slice_count` ni `quantum`, y ya usa `seL4_Yield`. No es un fix propio. | Media |
| M06 | `second-build/README.md:14`, `:31` | Fixes de EOI y read-back en `pit_personality.c` | `pit_personality.c` es idéntico a first-build. | Media |
| M07 | `second-build/README.md:15`, `:32` | ATA timeout/LBA48 y DMA callback/scatterlist | `ata_personality.c` y `dma_personality.c` son idénticos a first-build. | Media |
| M08 | `second-build/README.md:16`, `:33` | ECN en netstack y validación MAC/promiscuo en NIC | `netstack_personality.c` y `nic_personality.c` son idénticos a first-build. | Media |
| M09 | `second-build/README.md:17` | RTC IRQ ack y secuencia IOPORT | `rtc_personality.c` es idéntico a first-build. | Media |
| M10 | `second-build/README.md:25` | "`src/tests/exec_payload.S`" | Ese archivo no existe; el real es `second-build/src/exec-payload/payload.S` (y `src/tests/exec_payload.h`). | Media |
| M11 | `second-build/README.md:36` | "`scripts/config`" | No existe. `second-build/scripts/` solo tiene `build-from-source.sh`, `install-tests-and-run.sh`, `make-gif.py` y `run-qemu.sh`. | Media |
| M12 | `second-build/README.md:42` | "Tests openat syscall (syscall #2)... border case with empty path" | `openat` es el syscall 257 en x86_64 (#2 es `open`), y `openat_personality.c` no prueba path vacío: solo abre `/tmp/test_sel4.txt`. | Media |
| M13 | `second-build/README.md:38-46` | Lista de "New personality tests added" | Omite `close_personality.c`, que agrega 4 tests habilitados (`CLOSE0001`-`CLOSE0004`). | Media |
| M14 | `second-build/README.md:22-24` | "New files added in this build (not present in `first-build`)" | `pci_personality.c` sí está en first-build. Además `scheduler.c`, `pit_personality.c`, `ata_personality.c`, etc. son archivos stock de seL4test, no código nuevo del proyecto. | Media |
| M15 | `BUILD.md:11`; `first-build/README.md:41`; `first-build/MANIFEST.txt:5`; `second-build/README.md:73` | seL4test manifest revision `0bcff49` | `scripts/build-sel4test.sh:16`, `first-build/scripts/build-from-source.sh:15` y `second-build/scripts/build-from-source.sh:15` hacen `repo init ... -b master`, sin pin. Fijar `0bcff49` en los scripts o no afirmar una revisión exacta. | Media |
| M16 | `second-build/scripts/run-qemu.sh:9` vs `second-build/MANIFEST.txt:13-15` (y formato de `BUILD.md:56-59`) | `-append "console=ttyS0 panic=-1 oops=panic nokaslr"` | El comando QEMU documentado no incluye `-append`; además son parámetros de kernel Linux, no de seL4. Unificar una sola invocación. | Media |

### Severidad baja

| ID | Archivo:línea | Qué dice | Qué debería decir / realidad | Severidad |
|---|---|---|---|---|
| B01 | `second-build/README.md:3` | "forked from the official `first-build`" | `first-build` es un bundle de este mismo repo, no una fuente "oficial". | Baja |
| B02 | `second-build/README.md:3` | "running as a microkernel atop Linux Mint 22.3" | Mint es el host que ejecuta QEMU; seL4 corre sobre el hardware emulado, no "sobre Mint". | Baja |
| B03 | `second-build/README.md:65-69` | Pasos de rebuild numerados "# 2." dos veces | Renumerar (2 y 3). | Baja |
| B04 | `second-build/scripts/run-qemu.sh:2` | "Run the published first build in QEMU." | Comentario obsoleto: el script vive en `second-build/`. | Baja |
| B05 | `README.md:96-97` | "the appendix of `TESIS.md`" | `TESIS.md` no tiene apéndice; termina en la sección 10. | Baja |
| B06 | `BUILD.md:66` | "the authoritative code is `src/tests/`" | El `src/tests/` de la raíz no contiene `openat_personality.c`, `write_personality.c`, `close_personality.c` ni `netstack_personality_base.c` del second-build; no es autoritativo para ese bundle. | Baja |
| B07 | `second-build/MANIFEST.txt:1` | "Project: seL4 Linux Integration - first build" | Debería decir "second build". | Baja |

## Verificado y consistente (sin observación)

- Artefactos de first-build: tamaños 1.166.352 B y 4.602.840 B y SHA-256 reales coinciden con `BUILD.md:27-28` y `first-build/MANIFEST.txt:10-11`.
- `144 passed, 59 disabled` coincide entre `README.md:72-75`, `TESIS.md:13`, `TESIS.md:93-94`, `TESIS.md:142`, `BUILD.md:37-43`, `first-build/README.md:27`, `first-build/README.md:49`, `first-build/MANIFEST.txt:8` y los dos logs de evidencia.
- Los 20 nombres de test de la tabla de `TESIS.md:70-91` existen en `src/tests/`; además son 20 los `DEFINE_TEST` compilados en x86_64 (EXEC0002 vive bajo `#else /* !CONFIG_ARCH_X86_64 */`).
- La invocación QEMU de `BUILD.md:56-59` coincide con `first-build/MANIFEST.txt:13-15` y `first-build/scripts/run-qemu.sh:5-8`.
- Las rutas listadas en `README.md:44-68` existen, y las de la tabla de `first-build/README.md:9-18` también.
- `second-build/config/build-settings.txt` es idéntico a `first-build/config/build-settings.txt`; no hay "ajustes" ahí.
- Los scripts que menciona `second-build/README.md` existen (`run-qemu.sh`, `build-from-source.sh`, `install-tests-and-run.sh`), salvo `scripts/config` (M11).
- La reconciliación de `second-build/src/tests/pci_personality.c` con `/tmp/opencode/sel4/work/projects/sel4test/.../pci_personality.c` coincide al momento de esta auditoría (aunque depende de un árbol externo y efímero).

## Las 3 más importantes

1. **No hay un resultado verificable del second-build**: `README.md:57,82` dice 144/59 y `MANIFEST.txt:8` dice 146/61; la única evidencia (144/59) es de first-build y `second-build/logs/` está vacío.
2. **El second-build no tiene artefactos**: `MANIFEST.txt:10-11` publica los mismos binarios y hashes que first-build, pero `second-build/` no contiene `kernel-x86_64-pc99` ni `sel4test-driver-image-x86_64-pc99`; por eso "Quick run (no build needed)" tampoco es cierto.
3. **Casi todos los "fixes" del README no existen en el árbol**: `diff -rq first-build/src second-build/src` solo marca `pci_personality.c` distinto (un comentario); `payload.S` es idéntico y no tiene línea 42, y las afirmaciones de configuración (373 gates, `MODULE_SIG_FORCE`, `lockdown`) no tienen símbolo ni archivo que las respalde.
