# First Build - seL4 Linux Integration

This is the first complete compiled build of the project: the seL4
microkernel plus the seL4test suite with all the personality, driver and
network test modules added in this repository.

## Sources

| Component | Revision |
|---|---|
| seL4test manifest (`github.com/seL4/sel4test-manifest`) | `master` (not pinned; `first-build/` records `0bcff49`) |
| seL4 kernel | `3d13332` |

Upstream source is fetched with the official manifest. The build scripts run
`repo init ... -b master`, so the seL4test revision is not pinned: `0bcff49`
is only recorded in `first-build/` and is not enforced. Nothing in the seL4
kernel was modified for this project.

## Toolchain

- gcc 13.3.0 (Ubuntu 13.3.0-6ubuntu2~24.04.1)
- cmake 4.5.1
- ninja 1.13.2

## Artifacts (`first-build/`)

| File | Size | SHA-256 |
|---|---|---|
| `kernel-x86_64-pc99` | 1.166.352 B | `cfefdf28aa1bb247baa2fe5be6d52c7d997185b92e89a1edebe3a83104fdf50a` |
| `sel4test-driver-image-x86_64-pc99` | 4.602.840 B | `eaf74d7df337cd31429abf33fe00dd9105f2a6c3d37c798c397cffec80e139df` |

`MANIFEST.txt` contains the same data plus the exact QEMU invocation.

## Verification

The suite was run twice on cold boots of the VM:

```
Test suite passed. 144 tests passed. 59 tests disabled.
All is well in the universe
```

Both runs are included as evidence (`evidence/sel4-suite.log` and
`evidence/sel4-suite-coldboot2.log`). The 144 tests include the 124 stock
seL4test tests plus 20 added by this project.

## Reproduce

```bash
./scripts/build-sel4test.sh          # fetch + configure + compile
./scripts/install-tests.sh <work>    # copy the tests and run the suite
python3 scripts/make-gif.py evidence/sel4-suite.log sel4-suite.gif
```

## Run the published image

```bash
qemu-system-x86_64 \
  -cpu Nehalem,-vme,+pdpe1gb,-xsave,-xsaveopt,-xsavec,-fsgsbase,-invpcid,+syscall,+lm,enforce \
  -smp 1 -nographic -serial mon:stdio -m size=3G \
  -kernel kernel-x86_64-pc99 -initrd sel4test-driver-image-x86_64-pc99
```

## Limits

- This is seL4 with its test suite, not Linux Mint running on seL4.
- The compiled image is provided for reproducibility and evidence; the
  authoritative code for the first build is `src/tests/`. The tests added by
  the second build live in `second-build/src/tests/` (see
  `second-build/tests-new.txt`), not in `src/tests/`.
