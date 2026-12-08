# seL4 Linux Integration - thesis and code

Thesis work on building a "Linux personality" (ABI and services) on top of
the seL4 microkernel, with tests that run inside the official seL4test suite.

## Authorship and licenses

- **Thesis** (`TESIS.md`): author **0c0d3**, licensed under
  **Creative Commons Attribution 4.0 International (CC-BY-4.0)**.
- **Code**: released under **MIT** for anyone to use, modify and
  redistribute. Files integrated into seL4test keep their original
  **BSD-2-Clause** headers.
- This README is shared with the thesis under CC-BY-4.0.

## Third-party licenses used or referenced

| Project | License | Use |
|---|---|---|
| seL4 | BSD-2-Clause (docs CC-BY-SA-4.0) | microkernel the tests run on |
| seL4test | BSD-2-Clause (docs CC-BY-SA-4.0) | test suite and framework |
| Linux kernel | GPL-2.0 | base build configuration only |
| musl | MIT | libc used by the seL4test environment |
| nanopb | zlib | protocol generation inside the build |
| protobuf | BSD-3-Clause | protoc compiler for the build |
| kernel-hardening-checker | GPL-3.0 | static configuration analysis |
| Linux Mint 22.3 | mixed free-software licenses (Linux kernel GPL-2.0; Mint tools GPL-2+/GPL-3+; Cinnamon/Nemo GPL-2+) | host OS used to build and run the QEMU VM |
| NVIDIA proprietary driver | proprietary (NVIDIA license terms) | installed on the host; not part of this repository and not redistributed |

Every project keeps the license of its respective owners. This repository
only adds the new code of the personality tests.

### Host environment note

The project was built and the VM was run on Linux Mint 22.3 (Cinnamon).
Mint is a GNU/Linux distribution: its components carry their own licenses (the
Linux kernel is GPL-2.0; most of Mint's own tools are GPL-2+ or GPL-3+), and
its trademark and artwork are not covered by those code licenses. The
proprietary NVIDIA kernel driver installed on the host is closed source,
governed by NVIDIA's license terms, and is not included or redistributed
here.

## Contents

- `TESIS.md`: thesis document (problem, architecture, methodology, results,
  limits, roadmap).
- `src/tests/`: the personality/driver test modules added to seL4test:
  - `linux_personality.c`: mmap, pipe, socket, socketpair, fork/exec+wait,
    simple epoll.
  - `vfs_personality.c`: fd table, pipe, in-memory file, errno-style errors.
  - `epoll_personality.c`: level-triggered epoll add/del/wait.
  - `shm_personality.c`: shared memory between two processes.
  - `tcp_personality.c`: TCP-like connection with chunking and checksum.
  - `exec_personality.c`: load and run an ELF in a new process.
  - `dma_personality.c`: DMA manager without IOMMU, bounce buffer and range
    validation.
  - `irq_personality.c`: IRQ delivery to a notification with ack and badge.
  - `pci_personality.c`: PCI enumeration through IOPort caps.
  - `netstack_personality.c`: Ethernet/IPv4/ARP/UDP with safe parsing.
  - `rtc_personality.c`, `ata_personality.c`, `fb_personality.c`,
    `pit_personality.c`, `nic_personality.c`: RTC/CMOS, ATA PIO, framebuffer,
    PIT timer and NIC probe drivers.
- `src/exec-payload/`: source of the tiny ELF payload used by the exec test.
- `docs/agent-notes/`: design notes of each module (APIs, risks, limits).
- `docs/driver-framework/`: driver skeleton (MMIO, IRQ, DMA ring) and notes.
- `config/`: kernel configuration of the build and the main build settings.
- `evidence/`: full QEMU console log of the suite run.
- `scripts/`: build the seL4test workspace, install the tests and run the
  suite, and regenerate the GIF.

## Results

The full seL4test suite passes with **144 tests** (124 stock + 20 new
personality/driver tests) on QEMU x86_64, including the driver modules
(PCI, IRQ, DMA, RTC, ATA, PIT, NIC) and the network stack. It was verified on
**two cold boots** of the VM with identical results.

The compiled artifacts of the first build are in `first-build/` with
their checksums and QEMU invocation (`MANIFEST.txt`); see `BUILD.md`.

## GIF

`sel4-suite.gif`: terminal recording of the real seL4 VM output (kernel
banner, each test running, PASSED lines and the final suite summary).

## Known limits

- This is not Linux Mint running on seL4: it is the ABI personality and
  userspace driver layer on top of the verified microkernel.
- No DRM/GPU stack exists for seL4; NVIDIA does not run natively.
- Without IOMMU there is no real DMA isolation (mitigated with bounce buffers
  and range validation and documented as such).
- No kernel is impenetrable: zero-days cannot be tested by definition.

## Build and run

See `scripts/` and the appendix of `TESIS.md`: build with the official
`sel4test-manifest`, CMake/Ninja, and `./simulate` for QEMU.
