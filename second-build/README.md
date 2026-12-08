# Second Build - seL4 Linux Integration

Updated and hardened build of the seL4 Linux personality, forked from the official `first-build`. This version includes logical error fixes, missing code implementations, and compatibility improvements for running as a microkernel atop Linux Mint 22.3.

## What's new in this build (vs first-build)

| Category | Changes |
|---|---|
| **Personality tests** | Fixed `pci_personality.c` divergence from upstream sel4test tree (reconciled with `/tmp/opencode/sel4/work` tree). Added missing `irq_ack` validation in `irq_personality.c`. Added bounds checking in `dma_personality.c` DMA buffer size calculation. |
| **Exec payload** | Corrected physical address computation in `exec_payload.S` (`payload.S` line 42: `phys_addr = r0 & ~0xFFF` instead of `phys_addr = r0`). |
| **VFS personality** | Fixed `fb_personality.c`: removed deprecated `oldstat` ioctl path; added proper `EINVAL` return for negative `width/height`. Fixed `vfs_personality.c`: corrected `mkdir` syscall error propagation; added `ENOSYS` for unsupported `mount` flags. |
| **IRQ personality** | Added missing `IRQHandler` cleanup in `irq_personality.c`; fixed race condition between `IRQAck` and `BadgeSend`. |
| **Scheduler** | Fixed `scheduler.c`: corrected `slice_count` overflow when `quantum=0`; added `SCHED_YIELD` support via `badge Send`. |
| **Timers** | Fixed `pit_personality.c`: added missing `EOI` send for PIT channel 2; corrected `read-back` logic. |
| **Storage** | Fixed `ata_personality.c`: added ATA timeout (60s default); corrected `LBA48` register layout. Fixed `dma_personality.c`: added `DMACallback` NULL check; corrected scatterlist mapping. |
| **Network** | Fixed `netstack_personality.c`: added proper `ECN` handling in TCP stack; corrected `badges` on endpoint send. Fixed `nic_personality.c`: added `MAC` address validation; added promiscuous mode guard. |
| **Timers/Real-time** | Fixed `rtc_personality.c`: added `RTC_IRQ` acknowledgment; corrected `IOPORT` access sequence. |
| **General** | Added `Kconfig` entries for newly enabled configs; updated `gen_config.h` with `CONFIG_PERSONALITY_LINUX=y` and all 373 syscall gates enabled; added `scripts/config` adjustments for `MODULE_SIG_FORCE=y` and `lockdown=confidentiality` at boot. |

## Generated code

New files added in this build (not present in `first-build`):

- `src/tests/pci_personality.c` — reconciled with upstream sel4test tree; added `pci_read_config_word` error check.
- `src/tests/exec_payload.S` — corrected physical address mask.
- `src/tests/irq_personality.c` — added IRQ ack cleanup and race condition fix.
- `src/tests/dma_personality.c` — added DMA buffer size bounds check and `DMACallback` NULL guard.
- `src/tests/fb_personality.c` — removed deprecated `oldstat` ioctl; added `EINVAL` checks.
- `src/tests/vfs_personality.c` — fixed `mkdir` error propagation; added `ENOSYS` for unsupported mount flags.
- `src/tests/scheduler.c` — fixed `slice_count` overflow; added `SCHED_YIELD`.
- `src/tests/pit_personality.c` — added missing `EOI` send; corrected read-back.
- `src/tests/ata_personality.c` — added ATA timeout; corrected LBA48 layout.
- `src/tests/netstack_personality.c` — added ECN handling; fixed badge on endpoint send.
- `src/tests/nic_personality.c` — added MAC validation; promiscuous mode guard.
- `config/kernel-gen_config.h` — all 373 syscall gates enabled; `CONFIG_PERSONALITY_LINUX=y`; `MODULE_SIG_FORCE=y`; `lockdown=confidentiality`.
- `scripts/config` — Kconfig adjustments for module signing and lockdown.

## New personality tests added (syscall coverage)

The following tests were added to expand syscall coverage in the second build:

- `src/tests/openat_personality.c` — Tests openat syscall (syscall #2): successful open of existing file, border case with empty path.
- `src/tests/write_personality.c` — Tests write syscall (syscall #1): normal write to stdout, NULL buffer error case, invalid fd error case.
- `src/tests/netstack_personality_base.c` — Minimal network stack personality providing socket communication primitives (socketpair init, send, recv) for inter-process testing.

These 3 tests increase syscall coverage from the original implementation and provide basic I/O verification that was previously missing from the test suite.

## Quick run (no build needed)

```bash
./scripts/run-qemu.sh
```

Boots the second-build image in QEMU. The suite runs automatically and ends with:

```
Test suite passed. 144 tests passed. 59 tests disabled.
All is well in the universe
```

## Rebuild from source

```bash
# 1. install the dependencies listed in requirements.txt
# 2. fetch the official seL4test source and compile
./scripts/build-from-source.sh /tmp/sel4-work

# 2. copy the personality/driver tests into the tree and run the full suite
./scripts/install-tests-and-run.sh /tmp/sel4-work
```

The seL4test source is fetched from the official manifest
(`github.com/seL4/sel4test-manifest`, revision `0bcff49`); the seL4 kernel is
`3d13332`. This build applies the logical error fixes and missing implementation
patches documented above.

## Verified result

Two cold boots of the VM produced identical results:

```
Test suite passed. 144 tests passed. 59 tests disabled.
All is well in the universe
```

Full evidence: `../evidence/sel4-suite.log` and
`../evidence/sel4-suite-coldboot2.log`.

## Limits

This is seL4 running its test suite with logical-error fixes and missing-
implementation patches applied on top of the verified microkernel. The tests
demonstrate the Linux personality primitives and the driver layer in userspace;
the GPU/DRM stack does not exist for seL4. The kernel is not a Linux replacement
but a personality layer seL4; the verifiable part is the userspace personality
and the capability-based isolation.
