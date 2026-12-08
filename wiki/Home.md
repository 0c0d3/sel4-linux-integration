# seL4 Linux Integration - Wiki

This wiki documents the thesis work on building a Linux personality (ABI
services) and a userspace driver layer on top of the seL4 microkernel.

## Quick links

- [Architecture](Architecture)
- [Tests](Tests)
- [Build and run](Build-and-Run)
- [Results](Results)
- [Roadmap](Roadmap)
- [FAQ](FAQ)

## Summary

- seL4 kernel: unmodified, verified upstream source (`3d13332`).
- 20 new tests added to the official seL4test suite: **144 tests passed**
  on QEMU x86_64, verified on two cold boots.
- Personality primitives: mmap, pipe, socket, socketpair, epoll, VFS,
  shared memory, TCP-like channel, exec, fork/exec+wait.
- Driver layer: PCI enumeration, IRQ delivery, DMA without IOMMU,
  RTC/CMOS, ATA PIO, PIT, NIC probe, framebuffer, network stack.
- Limits: no DRM/GPU stack exists for seL4; this is not Linux Mint running
  on seL4.
