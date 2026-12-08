# First Build - seL4 Linux Integration

Self-contained bundle of the first build: compiled artifacts, the test
sources used, the kernel build configuration, and the scripts to run or
rebuild it.

## What is in this folder

| Path | Description |
|---|---|
| `kernel-x86_64-pc99` | compiled seL4 kernel |
| `sel4test-driver-image-x86_64-pc99` | compiled seL4test root task + all tests |
| `MANIFEST.txt` | sizes, SHA-256 and exact QEMU invocation |
| `src/tests/` | the personality/driver test modules used in this build |
| `src/exec-payload/` | payload source for the exec test |
| `config/` | kernel `gen_config.h` and main build settings |
| `scripts/` | run, rebuild and GIF scripts |
| `requirements.txt` | system and Python dependencies |

## Quick run (no build needed)

```bash
./scripts/run-qemu.sh
```

It boots the published image in QEMU. The suite runs automatically and ends
with `Test suite passed. 144 tests passed. 59 tests disabled.`

## Rebuild from source

```bash
# 1. install the dependencies listed in requirements.txt
# 2. fetch the official seL4test source and compile
./scripts/build-from-source.sh /tmp/sel4-work

# 3. copy the tests into the tree and run the full suite
./scripts/install-tests-and-run.sh /tmp/sel4-work
```

The seL4test source is fetched from the official manifest
(`github.com/seL4/sel4test-manifest`, revision `0bcff49`); the seL4 kernel is
`3d13332`. Nothing in the seL4 kernel was modified.

## Verified result

Two cold boots of the VM produced identical results:

```
Test suite passed. 144 tests passed. 59 tests disabled.
All is well in the universe
```

Full evidence: `../evidence/sel4-suite.log` and
`../evidence/sel4-suite-coldboot2.log`.

## Limits

This is seL4 running its test suite, not Linux Mint on seL4. The tests
demonstrate the Linux personality primitives and the driver layer in
userspace; the GPU/DRM stack does not exist for seL4.
