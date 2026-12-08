# Results

## Suite

```
Test suite passed. 144 tests passed. 59 tests disabled.
All is well in the universe
```

- Stock seL4test base: 124 tests.
- Added by this project: 20 tests.
- Verified on **two cold boots** of the VM with identical results.

## Static hardening analysis

`kernel-hardening-checker` over the build configuration:
**151 checks OK / 109 FAIL**. Most FAILs come from the grsecurity / CLIP OS /
GrapheneOS profiles, which would disable user namespaces, io_uring, BPF,
tracing, staging drivers, 32-bit compatibility, etc. Those are intentionally
not applied because the desktop needs them.

## Evidence

- `evidence/sel4-suite.log` - first cold boot, full QEMU console.
- `evidence/sel4-suite-coldboot2.log` - second cold boot.
- `sel4-suite.gif` - animated rendering of the suite output.
