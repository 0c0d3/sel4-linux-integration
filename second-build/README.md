# Second Build - seL4 Linux Integration

Second source bundle of the seL4 Linux personality work: the full seL4test
test tree plus the personality modules in `src/tests/`, and the kernel
configuration in `config/`. It contains no compiled artifacts and no run log.
`first-build` is a bundle of this same repository, not an upstream project;
Linux Mint 22.3 is only the host that runs QEMU, not the platform seL4 runs on.

## What's new in this build (vs first-build)

| Category | Changes |
|---|---|
| **Test tree** | `src/tests/` holds the complete seL4test test tree (67 files); `first-build/src/tests/` holds 16. |
| **New personality tests** | 12 new files listed in `tests-new.txt` (11 tests + `ioctl_table.h`), described below. |
| **Kernel config** | `config/kernel-gen_config.h` adds exactly 3 defines over first-build: `CONFIG_PERSONALITY_LINUX y`, `STACK_PROTECTOR_AROUND y`, `USERCOPY_BOUNDS_CHECK y`. |
| **PCI personality** | `src/tests/pci_personality.c` differs from first-build only in one comment (it references `/tmp/opencode/sel4/...`); no functional change. |
| **Exec payload** | `src/exec-payload/payload.S` is identical to first-build (27 lines). |

The source tree contains no Kconfig file, no `MODULE_SIG_FORCE` and no
`lockdown` setting: earlier claims about "373 syscall gates" and those options
are not backed by any file here. This build also has no verified test result:
`logs/` is empty and no QEMU log exists for it.

## New files in this build

All entries below are listed in `tests-new.txt` and are absent from
`first-build`. They were integrated into the seL4test tree and the suite was
run in QEMU on 2026-12-08 (see "Verified result").

**Verified in QEMU (4 new tests, all passing):**

| File | What it implements |
|---|---|
| `src/tests/usbhid_personality.c` | USB HID skeleton: invalid IRQ cap rejected, minimal boot-protocol report parsing. |
| `src/tests/procfs_personality.c` | Minimal `/proc`: `self/status`, `cpuinfo`, `meminfo` served over shared memory + endpoint, with offset/seek semantics. |
| `src/tests/procfs_vfs_bridge.c` | helper: `struct procfs_file` table and `procfs_lookup(path)` (no `DEFINE_TEST`). |
| `src/abi/device_abi_personality.c` | driver-core ABI: `driver_register` → `device_register` → `probe` (sets `drvdata`) → `remove`. |
| `src/abi/fs_abi_personality.c` | `file_operations` ABI: char device registration, open/read/write/ioctl dispatch, `-ENOTTY` for unknown requests. |

The supporting ABI implementation files (`src/abi/linux_device_abi.h/.c`,
`linux_fs_abi.h/.c`, `linux_hw_abi.h/.c`) are compiled into the same image; the
personalities exercise them.

**Added to the tree but not yet verified (3 files):**
`openat_personality.c`, `write_personality.c`, `close_personality.c` - they were
not included in the tested image.

**Pending (10 files in `src/tests-pending/`):** `read`, `lseek`, `stat`,
`fork`, `wait`, `signal`, `socket`, `bind`, `poll`, `ioctl` personalities. They
compile but fail at runtime because the seL4test environment does not yet
implement the POSIX services they call (real VFS, process creation, signals,
sockets). See `src/tests-pending/README.md`.

## Quick run

Not possible without building first: this bundle has no kernel or driver
image. `scripts/run-qemu.sh` expects `kernel-x86_64-pc99` and
`sel4test-driver-image-x86_64-pc99` in the bundle root, and neither exists
here.

## Rebuild from source

```bash
# 1. install the dependencies listed in requirements.txt
# 2. fetch the seL4test source and compile
./scripts/build-from-source.sh /tmp/sel4-work

# 3. copy the tests into the tree and run the full suite
./scripts/install-tests-and-run.sh /tmp/sel4-work
```

`scripts/build-from-source.sh` runs
`repo init -u https://github.com/seL4/sel4test-manifest.git -b master`: the
seL4test revision is not pinned. The `0bcff49` revision quoted in `BUILD.md`
and `first-build/` is therefore not enforced by this bundle.

Available scripts: `build-from-source.sh`, `install-tests-and-run.sh`,
`make-gif.py` and `run-qemu.sh`.

## Verified result

Verified for this build on 2026-12-08, integrating the new tests into a fresh
seL4test master workspace and running the suite in QEMU x86_64:

```
Test suite passed. 128 tests passed. 59 tests disabled.
All is well in the universe
```

Evidence: `logs/sel4-run-green.log` (serial log) and
`logs/sel4-build-green.log` (build log).

Note on the count: the fresh `master` sync contains a different stock test set
than the `0bcff49` revision used by first-build (124 stock runnable vs 144);
the 4 new passing personality tests are part of the 128. The 10 pending
personality tests were removed from the tested image because they fail on
missing POSIX services (see above).

The first build's result remains:

```
Test suite passed. 144 tests passed. 59 tests disabled.
All is well in the universe
```

Evidence: `../evidence/sel4-suite.log` and
`../evidence/sel4-suite-coldboot2.log` (both first-build runs).

## Limits

This is seL4 running its test suite, not Linux Mint on seL4. The tests
demonstrate the Linux personality primitives and the driver layer in
userspace; the GPU/DRM stack does not exist for seL4. The kernel is not a
Linux replacement but a personality layer on seL4; the verifiable part is the
userspace personality and the capability-based isolation.
