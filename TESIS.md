# Thesis: Linux personality on the seL4 microkernel

Work status, architecture, measured evidence and roadmap.
Last updated: 2026-12-08.

## 1. Abstract

This work explores the construction of a "Linux personality" on top of the
seL4 microkernel: a set of userspace servers that provide the ABI expected by
Linux Mint (mmap, pipe, socket, socketpair, processes, epoll) without modifying
the verified kernel.

Current result: **seL4test suite with 144 tests passed** (124 stock + 20 new
personality/driver tests), on QEMU x86_64.

## 2. Problem statement

Mint needs the Linux ABI (373 syscalls defined in `asm/unistd_64.h`; only 60
distinct ones appear when starting 7 typical programs), plus `/proc`, `/sys`,
`ioctl` on hundreds of devices and 131 driver modules. seL4 exposes 47 kernel
invocations (IPC, capabilities, memory, threads, IRQs); it has no fork, exec,
socket, pipe or mmap.

Thesis question: **can the existing Linux ABI be implemented on seL4 while
keeping the verified kernel intact?** Yes, in principle (drivers and servers
live in userspace), but that is the construction of a new operating-system
component, not a kernel swap.

## 3. State of the art

- gVisor: Linux ABI emulation in userspace on another kernel.
- WSL1: Linux ABI on Windows NT.
- Wine: Windows ABI on Linux.
- seL4 + Linux as a guest (CamkesVM): Linux runs in a VM on seL4.
- Redox, Managarm: microkernel OSes with partial POSIX/Linux compatibility.

This work differs because it is measured inside the official seL4test suite,
with every primitive as an executable test.

## 4. Proposed architecture

```
+--------------------------------------------------------------+
|  Mint applications (Chrome, Firefox, Cinnamon, systemd...)   |
|  Linux ABI: 373 syscalls + /proc + /sys + ioctl + netlink     |
+--------------------------------------------------------------+
|  Personality servers (userspace, NOT verified)               |
|  - process server (fork/exec/wait)                            |
|  - memory server (mmap, shm)                                  |
|  - vfs/pipe server                                           |
|  - socket server (endpoint IPC)                               |
|  - epoll server (badges on endpoint)                          |
|  - ported Linux drivers: nvme, net, usb, gpu...               |
+--------------------------------------------------------------+
|  seL4 (microkernel, verified) - 47 invocations, ~81k lines    |
+--------------------------------------------------------------+
```

## 5. Methodology

- Reproducible: official `sel4test-manifest`, CMake/Ninja build.
- Test-driven: every primitive is added as a `DEFINE_TEST` in
  `apps/sel4test-tests/src/tests/` and runs on QEMU x86_64.
- Acceptance criterion: the full suite must pass (no FAIL).
- Live correction: on every build or test failure the code is adjusted and
  the suite is re-run.

## 6. Measured results

| Test | What it demonstrates | seL4 mechanism | Result |
|---|---|---|---|
| LMMAP0001 | mmap: map, use and unmap a page | UntypedRetype -> Frame + VSpace Map | PASSED |
| LPIPE0001 | pipe: shared memory + handshake | shared Frame + Notification | PASSED |
| LSKTP0001 | bidirectional socketpair | 2 Endpoints + Send/Recv | PASSED |
| LSOCK0001 | socket request/response | Endpoint + message registers | PASSED |
| LPROC0001 | fork/exec + waitpid | new Process (CSpace/VSpace/ELF) | PASSED |
| LEPOL0001 | epoll: multiplex 2 sources | Endpoint + badges | PASSED |
| LVFS0001 | minimal VFS: fds, pipe, memfile, errno errors | Frame + Notification + fd table | PASSED |
| EPOLL0001 | epoll add/del/wait level-triggered, 3 sources | Notifications with badges | PASSED |
| LSHM0001 | POSIX shm between two processes | vspace_share_mem (same frame, 2 VSpaces) | PASSED |
| TCP0001 | TCP-like: accept by badge, full-duplex stream with checksum | Endpoints + 116-word chunks | PASSED |
| EXEC0001 | exec of an embedded ELF in a new process | sel4utils_elf_load + spawn_process | PASSED |
| DMA0001 | DMA manager: alloc/free, uncached, bounce buffer, validation | vka_utspace_paddr / Page_GetAddress | PASSED |
| IRQ0001 | IRQ 4 (COM1) delivered to a notification, acked and badged | IRQControl + IRQHandler + IOAPIC | PASSED |
| PCICONF0001 | PCI bus 0 enumeration through IOPort caps | seL4_X86_IOPort_In32/Out32 | PASSED |
| RTCCMOS001 | CMOS date/time through IOPorts | In8/Out8, BCD conversion | PASSED |
| ATA0001 | IDENTIFY + MBR read in PIO mode | IOPorts 0x1F0-0x1F7 | PASSED |
| NET0001 | Ethernet/ARP/IPv4/UDP with safe parsing | own buffers + loopback | PASSED |
| FB0001 | PCI VGA + uncached MMIO mapping | IOPort + vspace | PASSED |
| PIT0001 | PIT channel 2 one-shot + read-back | IOPorts 0x40-0x43 | PASSED |
| NIC0001 | detect NIC, map BAR0, read MAC | PCI + uncached MMIO | PASSED |

Path of the count: 124 tests (stock) -> 127 -> 128 -> 129 -> 130 -> 131 ->
133 -> 135 -> 136 -> 137 -> 138 -> 141 -> 142 -> **144 tests passed**.

A userspace driver skeleton was also documented (uncached MMIO, IRQ handler,
DMA ring, IRQ loop). Findings from the tree: APIs exist for MMIO and IRQ, but
there is NO ACPI `_PRT` parser, MSI/MSI-X allocator, shared-IRQ support,
IOMMU enabled for DMA isolation, write-combining for the framebuffer, or
DRM/GEM/firmware/power stack for the GPU.

## 7. Feasibility analysis: full Mint

Measured limits:

- 373 syscalls in the Linux x86_64 ABI; 60 distinct ones in trivial use.
- glibc exports 38 ABI versions (up to GLIBC_2.39).
- 389 system libraries use ioctl.
- Chrome: 51 references to /proc and 48 to /sys.
- 131 driver modules loaded.
- NVIDIA driver: 219,653 lines of C/H, 142 Linux headers,
  947 imported Linux kernel symbols (298+105+258+286).

Conclusion: feasible as a long-term research project (team, years), not as a
one-shot change. The verifiable part today is the userspace personality; the
drivers (GPU included) are the biggest obstacle and do not exist for seL4 in
general form.

## 8. Threat model

- seL4's guarantee holds for the kernel (isolation, capabilities).
- The personality servers are NOT verified: a bug there is a userspace bug
  with that server's privileges. It is mitigated with least privilege (each
  server gets only the caps it needs) and tests.
- The NVIDIA driver is closed source: not auditable, runs with its server's
  privileges.

## 9. Roadmap

Phase 1 (done): memory, IPC, process and multiplexing primitives.
Phase 2: arbitrary ELF `exec` + minimal VFS + multi-process POSIX shm.
Phase 3: network (TCP/UDP socket over the ported NIC driver) + full epoll.
Phase 4: port base drivers (nvme, r8169, usbhid) to seL4 userspace.
Phase 5: GPU (via a Linux guest with passthrough, or reimplementation).
Phase 6: run real Mint programs, measure.

## 10. Conclusions

- seL4 cannot "replace Mint's kernel" without first building the Linux
  personality and the drivers.
- The ABI can indeed be implemented in userspace on seL4 without touching the
  verified kernel; 20 new tests demonstrate it.
- No kernel is impenetrable; what can be verified is attack-surface reduction
  and capability-based isolation.
