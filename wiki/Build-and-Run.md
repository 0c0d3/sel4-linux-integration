# Build and run

## Run the published build

The `first-build/` folder is self-contained:

```bash
cd first-build
./scripts/run-qemu.sh
```

## Rebuild from source

```bash
cd first-build
# install the dependencies listed in requirements.txt
./scripts/build-from-source.sh /tmp/sel4-work
./scripts/install-tests-and-run.sh /tmp/sel4-work
```

The build fetches the official seL4test source from
`github.com/seL4/sel4test-manifest` (revision `0bcff49`); the seL4 kernel
revision is `3d13332`. Nothing in the kernel is modified.

## Toolchain used for the published build

- gcc 13.3.0
- cmake 4.5.1
- ninja 1.13.2

## Artifacts

| File | Size | SHA-256 |
|---|---|---|
| `kernel-x86_64-pc99` | 1,166,352 B | `cfefdf28aa1bb247baa2fe5be6d52c7d997185b92e89a1edebe3a83104fdf50a` |
| `sel4test-driver-image-x86_64-pc99` | 4,602,840 B | `eaf74d7df337cd31429abf33fe00dd9105f2a6c3d37c798c397cffec80e139df` |
