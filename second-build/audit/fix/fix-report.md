# Informe de corrección documental

- Fecha: 2026-12-08
- Origen: `second-build/audit/docs-consistency.md` (31 inconsistencias: 8 altas, 16 medias, 7 bajas)
- Repo: `sel4-linux-integration`

## Alcance

Archivos editados (los únicos permitidos):

- `second-build/README.md` (reescrito)
- `second-build/MANIFEST.txt` (reescrito)
- `README.md` (una línea: referencia al apéndice inexistente de `TESIS.md`)
- `TESIS.md` (sin cambios: ningún hallazgo de la auditoría lo señala; sus números 144/59 son consistentes)
- `BUILD.md` (segunda pasada: M15 y B06)
- `second-build/scripts/run-qemu.sh` (segunda pasada: sólo el comentario de la línea 2, B04)

`first-build/`, `src/` y `/tmp/opencode` no se tocaron. `first-build/` queda
como está porque es un artefacto histórico: sus documentos registran lo que se
publicó en su momento y no se reescriben.

## Resumen

| Estado | Cantidad |
|---|---|
| CORREGIDA | 30 |
| PENDIENTE | 1 (M15: corregido en `BUILD.md`; `first-build/README.md:41` y `first-build/MANIFEST.txt:5` quedan como están por ser artefacto histórico no editable) |
| NO APLICA | 0 |

Regla de verdad aplicada: el único resultado de tests con evidencia es
**144 passed / 59 disabled** (`first-build/evidence/sel4-suite.log:1625`,
`first-build/evidence/sel4-suite-coldboot2.log:1625` y
`/tmp/opencode/sel4-verify-report.txt`). El second-build no tiene log ni
artefactos propios, así que sus documentos ahora dicen "no verificado".

## Tabla de las 31 inconsistencias

| ID | Archivo | Estado | Corrección / razón | Evidencia |
|---|---|---|---|---|
| A01 | `second-build/MANIFEST.txt` | CORREGIDA | Se eliminó `146 passed, 61 disabled`. Ahora: "not verified for this build" y se cita 144/59 como único resultado verificado, atribuido a first-build. | Los logs de first-build dicen 144/59; no existe ningún log del second-build (`second-build/logs/` vacío). |
| A02 | `second-build/README.md`, `MANIFEST.txt` | CORREGIDA | Se eliminaron "These 3 tests" y "with 2 new personality tests". El README lista las 12 entradas reales de `tests-new.txt` (11 tests + `ioctl_table.h`). | `tests-new.txt` (12 entradas) y `ls second-build/src/tests/` (todas existen). |
| A03 | `second-build/MANIFEST.txt` | CORREGIDA | Se quitaron las dos líneas de artefactos con tamaños y SHA-256. Ahora: "Artifacts: none". | `find second-build -maxdepth 1 -name "*pc99*"` no devuelve nada. |
| A04 | `second-build/README.md` | CORREGIDA | "Quick run (no build needed)" pasó a "Quick run: not possible without building first", indicando que `run-qemu.sh` espera dos imágenes que no están en el bundle. | `ls second-build/*pc99*` falla; `run-qemu.sh` usa `-kernel kernel-x86_64-pc99 -initrd sel4test-driver-image-x86_64-pc99`. |
| A05 | `second-build/README.md` | CORREGIDA | "Verified result: two cold boots" pasó a "Not verified for this build", aclarando que la evidencia 144/59 pertenece al first-build. | `second-build/logs/` está vacío; los logs citados son `../evidence/sel4-suite*.log` de first-build. |
| A06 | `second-build/README.md` | CORREGIDA | Se eliminó la afirmación de `payload.S` línea 42 / `phys_addr`. Ahora dice que `src/exec-payload/payload.S` es idéntico a first-build (27 líneas). | `wc -l` = 27 en ambos; `diff` sin diferencias; no existe la línea 42. |
| A07 | `second-build/README.md` | CORREGIDA | Se eliminaron "Kconfig entries", "373 syscall gates", `MODULE_SIG_FORCE=y` y `lockdown=confidentiality`. Ahora se listan los 3 defines reales agregados. | `diff first-build/config/kernel-gen_config.h second-build/config/kernel-gen_config.h` agrega sólo `CONFIG_PERSONALITY_LINUX y`, `STACK_PROTECTOR_AROUND y`, `USERCOPY_BOUNDS_CHECK y`; no hay Kconfig ni esos símbolos en el árbol. |
| A08 | `second-build/README.md` | CORREGIDA | `netstack_personality_base.c` ya no figura como test: se menciona como helper sin `DEFINE_TEST`, no como una de las "3 tests". | `grep DEFINE_TEST second-build/src/tests/netstack_personality_base.c` no devuelve nada. |
| M01 | `second-build/README.md` | CORREGIDA | Se reemplazó "added `pci_read_config_word` error check" por la realidad: `pci_personality.c` difiere de first-build sólo en un comentario (ruta `/tmp/opencode/sel4/...`). | `diff` de ambos `pci_personality.c`: una sola línea de comentario. |
| M02 | `second-build/README.md` | CORREGIDA | Se eliminó "`irq_ack` validation". | No existe el símbolo `irq_ack`; `irq_personality.c` es idéntico a first-build. |
| M03 | `second-build/README.md` | CORREGIDA | Se eliminaron "`IRQHandler` cleanup" y el "race condition" `IRQAck`/`BadgeSend`. | `irq_personality.c` idéntico a first-build (`diff -rq`). |
| M04 | `second-build/README.md` | CORREGIDA | Se eliminaron los fixes de `fb_personality.c` y `vfs_personality.c`. | Ambos idénticos a first-build. |
| M05 | `second-build/README.md` | CORREGIDA | Se eliminó el fix de `scheduler.c` (`slice_count`, `SCHED_YIELD`). | `scheduler.c` es stock de seL4test (cabecera Data61); no contiene `slice_count` ni `quantum`. |
| M06 | `second-build/README.md` | CORREGIDA | Se eliminaron los fixes de EOI/read-back de `pit_personality.c`. | `pit_personality.c` idéntico a first-build. |
| M07 | `second-build/README.md` | CORREGIDA | Se eliminaron los fixes de ATA (timeout/LBA48) y DMA (callback/scatterlist). | `ata_personality.c` y `dma_personality.c` idénticos a first-build. |
| M08 | `second-build/README.md` | CORREGIDA | Se eliminaron los fixes de ECN en netstack y MAC/promiscuo en NIC. | `netstack_personality.c` y `nic_personality.c` idénticos a first-build. |
| M09 | `second-build/README.md` | CORREGIDA | Se eliminó el fix de RTC (IRQ ack, secuencia IOPORT). | `rtc_personality.c` idéntico a first-build. |
| M10 | `second-build/README.md` | CORREGIDA | Ya no se cita `src/tests/exec_payload.S`; se cita el archivo real `src/exec-payload/payload.S`. | `ls second-build/src/exec-payload/` = `build_payload.sh`, `payload.S`; en `src/tests/` sólo hay `exec_payload.h`. |
| M11 | `second-build/README.md` | CORREGIDA | Se eliminó `scripts/config`; se listan los scripts reales: `build-from-source.sh`, `install-tests-and-run.sh`, `make-gif.py`, `run-qemu.sh`. | `ls second-build/scripts/`. |
| M12 | `second-build/README.md` | CORREGIDA | Se eliminó la descripción "openat syscall (#2), empty path". El archivo ya no se describe con número de syscall ni caso de path vacío. | `openat_personality.c` abre `/tmp/test_sel4.txt`; no prueba path vacío. |
| M13 | `second-build/README.md` | CORREGIDA | Se menciona `close_personality.c` con sus 4 tests `CLOSE0001`-`CLOSE0004`. | `grep DEFINE_TEST close_personality.c` = 4. |
| M14 | `second-build/README.md` | CORREGIDA | La tabla de archivos nuevos ahora sólo lista entradas de `tests-new.txt`, todas ausentes en first-build; no incluye `pci_personality.c` ni archivos stock. | Para las 12 entradas: `[ -e first-build/src/tests/$f ]` es falso. |
| M15 | `BUILD.md`, `first-build/README.md`, `first-build/MANIFEST.txt`, `second-build/README.md` | PENDIENTE (parcial) | `second-build/README.md` y ahora `BUILD.md` dicen `repo init ... -b master` sin revisión fijada, y aclaran que `0bcff49` no está enforced. Sigue en `first-build/README.md:41` y `first-build/MANIFEST.txt:5`, que no se editan por ser artefacto histórico. | `grep "repo init"`: los tres scripts usan `-b master`. |
| M16 | `second-build/scripts/run-qemu.sh` vs `second-build/MANIFEST.txt` | CORREGIDA | El MANIFEST ya no duplica una invocación QEMU distinta: remite a `./scripts/run-qemu.sh`. El script conserva `-append` y no se puede editar (fuera del alcance), pero ya no hay dos invocaciones contradictorias documentadas. | `run-qemu.sh` es la única invocación en el bundle. |
| B01 | `second-build/README.md` | CORREGIDA | "forked from the official `first-build`" pasó a: `first-build` es un bundle de este mismo repo, no un proyecto upstream. | `first-build/README.md`: "Self-contained bundle of the first build". |
| B02 | `second-build/README.md` | CORREGIDA | "running as a microkernel atop Linux Mint 22.3" pasó a: Mint es sólo el host que ejecuta QEMU. | Nota de entorno de `README.md` raíz. |
| B03 | `second-build/README.md` | CORREGIDA | Pasos de rebuild renumerados 1, 2, 3. | Ver sección "Rebuild from source". |
| B04 | `second-build/scripts/run-qemu.sh:2` | CORREGIDA | El comentario pasó de "Run the published first build in QEMU." a "Run the second build in QEMU (build it first; see README.md)." | `head -3 second-build/scripts/run-qemu.sh`. |
| B05 | `README.md` | CORREGIDA | "the appendix of `TESIS.md`" pasó a "`BUILD.md`". | `grep -i appendix TESIS.md` no devuelve nada; TESIS termina en la sección 10. |
| B06 | `BUILD.md:66` | CORREGIDA | Ahora dice que `src/tests/` es autoritativo para el first build y que los tests agregados del second-build viven en `second-build/src/tests/` (ver `second-build/tests-new.txt`), no en `src/tests/`. | `ls src/tests/` (16 archivos) no incluye `socket_personality.c`, `fork_personality.c`, etc. |
| B07 | `second-build/MANIFEST.txt` | CORREGIDA | Línea 1: "Project: seL4 Linux Integration - second build". | `head -1 second-build/MANIFEST.txt`. |

## Verificación

Script: `second-build/audit/fix/check-consistency.sh` (sólo lectura).
Salida completa: `second-build/audit/fix/check-consistency.log`.

Re-ejecución tras corregir M15, B04 y B06: **FAIL (1 fallo)**.

- Único fallo: `tests-new.txt tiene 14 entradas (esperado 12)`. El script se
  escribió cuando `tests-new.txt` tenía 12 entradas; el archivo se actualizó
  después (mtime 2026-12-08 19:12) y ahora lista 14, todas existentes en
  `second-build/src/tests/`. No tiene relación con M15, B04 ni B06, y ni el
  script ni `tests-new.txt` están entre los archivos editables de esta tarea.
- Siguen en OK: `second-build/src/tests` (69 archivos) > `first-build/src/tests`
  (16); `README.md`, `TESIS.md`, `second-build/README.md` y
  `second-build/MANIFEST.txt` no contienen números de tests distintos de
  144 passed / 59 disabled; todas las rutas `src/tests/...` mencionadas en
  `second-build/README.md` existen; `second-build/MANIFEST.txt` no publica
  hashes ni tamaños de artefactos; sin afirmaciones de `MODULE_SIG_FORCE=y`,
  `lockdown=confidentiality` o "373 syscall gates enabled"; y
  `kernel-gen_config.h` agrega exactamente 3 defines sobre first-build.
