# Roadmap

Phase 1 (done): memory, IPC, process and multiplexing primitives.
Phase 2: arbitrary ELF `exec`, minimal VFS, multi-process POSIX shm.
Phase 3: full network stack (TCP/UDP) on the ported NIC driver, complete epoll.
Phase 4: port base drivers (nvme, r8169, usbhid) to seL4 userspace.
Phase 5: GPU - either a Linux guest with passthrough, or a DRM-like
  reimplementation (does not exist today for seL4).
Phase 6: run real Mint programs and measure.

## Open problems

- No MSI/MSI-X vector allocator, no shared IRQ support, no ACPI `_PRT`
  parser in the seL4 userspace frameworks.
- IOMMU is not enabled: no DMA isolation. Mitigations used: bounce buffers
  and range validation, documented as such.
- No DRM/GEM/firmware/power-management stack for the GPU.
- The personality servers are unverified userspace; seL4's guarantees apply
  to the kernel mechanisms only.
