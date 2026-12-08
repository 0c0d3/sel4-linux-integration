# FAQ

## Does Linux Mint run on seL4?

No. This project runs the seL4 microkernel with its official test suite, plus
a Linux personality layer and userspace drivers written for it. Mint itself
runs on Linux. Running Mint on seL4 would require the full Linux ABI
(373 syscalls) plus drivers for every device, implemented as userspace
servers - a long-term research effort, not a kernel swap.

## Is the seL4 kernel modified?

No. The seL4 kernel is built from the official manifest and is untouched.
All the new code lives in userspace test modules.

## Is the new code verified?

No. seL4's formal proofs cover the kernel. The personality servers and
drivers are ordinary userspace code covered by tests only.

## Is there DMA isolation?

No. The IOMMU is not enabled in this setup. The DMA module uses bounce
buffers and range validation, which reduce but do not eliminate the risk.

## Can the NVIDIA driver run on seL4?

Not natively. The driver is a Linux kernel module: 219,653 lines, 142 Linux
headers and 947 imported Linux kernel symbols. It would need a Linux
compatibility layer or a Linux guest.

## What was actually tested for "all attacks"?

- Syscall fuzzing (32/64-bit ABIs) inside the VM: no kernel BUG, oops,
  panic, GPF or warning.
- Static configuration analysis.
- Boot integrity and CPU mitigation inspection.

Zero-day vulnerabilities cannot be tested by definition: an unknown flaw
cannot be enumerated. Fuzzing is the closest available proxy.

## Licenses

- Thesis and documentation: CC-BY-4.0, author 0c0d3.
- Code: MIT (AI-generated code has no human copyright holder).
- Third-party components keep their own licenses: seL4 and seL4test
  BSD-2-Clause, musl MIT, nanopb zlib, protobuf BSD-3-Clause,
  kernel-hardening-checker GPL-3.0, Linux Mint components under their
  respective licenses (kernel GPL-2.0; Mint tools GPL-2+/GPL-3+).
