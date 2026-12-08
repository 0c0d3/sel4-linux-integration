# Architecture

```
+------------------------------------------------------------------+
| Mint applications (Chrome, Firefox, Cinnamon, systemd...)        |
| Linux ABI: 373 syscalls + /proc + /sys + ioctl + netlink          |
+------------------------------------------------------------------+
| Personality servers (userspace, NOT verified)                     |
|  process server   fork / exec / wait                              |
|  memory server    mmap / shm                                     |
|  vfs + pipe       file descriptors, pipes                        |
|  socket server    endpoint IPC, TCP-like channels                |
|  epoll server     badge multiplexing                             |
|  driver layer     PCI, IRQ, DMA, RTC, ATA, PIT, NIC, framebuffer  |
|  network stack    Ethernet / ARP / IPv4 / UDP                     |
+------------------------------------------------------------------+
| seL4 microkernel (verified) - 47 kernel invocations, ~81k lines  |
+------------------------------------------------------------------+
```

Key measurements that justify the design:

- Linux x86_64 ABI: 373 syscalls. seL4: 47 kernel invocations, none POSIX.
- NVIDIA kernel module: 219,653 lines of C/H, 142 Linux headers,
  947 imported Linux kernel symbols.
- This machine loads 131 Linux driver modules.

The seL4 kernel stays untouched: everything new lives in userspace, so the
kernel's formal guarantees are preserved (the new code is not verified).
