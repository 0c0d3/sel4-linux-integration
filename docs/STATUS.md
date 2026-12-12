# Status / honesty report

## What is real and evidenced

- **M0 (this commit):** a minimal Linux-ABI personality that runs a real,
  statically-linked x86_64 Linux ELF (`write` + `exit_group`) on top of seL4,
  booted under QEMU `pc99`. The serial transcript is in `evidence/boot-m0.txt`
  and the screen capture in `evidence/boot-m0.png` / `evidence/boot-m0.gif`.
- The ELF loader maps PT_LOAD segments into a seL4 VSpace and sets up a
  user-mode stack. (`src/personality/elf_load.*`, `src/runtime/guest_process.c`)
- The syscall dispatcher handles `write`, `brk`, `arch_prctl`, `uname`,
  `exit`/`exit_group`, and returns `-ENOSYS` for everything else, truthfully.
  (`src/personality/syscall.c`)
- Everything here builds as a normal host C unit (for the logic) and is wired
  as an sel4test app for the real boot. No code is faked.

## What is NOT done (the honest gap to "Linux on seL4")

Running a *real* Linux userspace (BusyBox, dropbear, curl) needs, at minimum:

| Gap | Why it matters | Status |
|---|---|---|
| ELF loader in the seL4 root task (map segments into a VSpace) | load the guest | **done (M1)** |
| Fault-endpoint syscall dispatch (seL4 fault -> decode -> reply) | run the guest | **done (M1, M3 VM-exit path)** |
| `mmap`/`brk`/`mprotect` over seL4 Untyped retype + frame map | memory | **done (M4, demand-paged)** |
| `open/read/write/close` over a ramfs / virtio-blk fs | files | **done (M2 ramfs + M6 writable/persistent block VFS)** |
| `futex`, `clone`, basic signals | threads / libc runtime | partial (M2) |
| virtio-blk + virtio-net drivers | disk + network | **done (M3 device model + M5 loopback net stack; NIC MMIO transport still stubbed, no real wire)** |
| virtio-gpu + input + a display server | graphical desktop | **partial (M8):** virtio-gpu + virtio-input + RAM fb console + in-VM shell; no real DRM/Wayland/X11 |
| vsock / virtio-console for host<->guest control | agent channel | not started |
| a real init + service supervision | usable system | **demo init (M9):** in-VM init spawns a shell + a service, reaps them, respawns the service on exit, and emits a boot report; not a real init system |
| real shell + coreutils + PATH lookup | usable command line | **M10:** `/bin/sh` (line editing, builtins, PATH exec via `posix_spawn`) + ELF `ls/cat/echo/uname` + `/bin/init` |
| interactive shell session | real command entry | **M11:** line discipline (erase/kill/CRLF) + virtio-input keyboard -> fd0 + scripted `echo hello-from-m21` proof |
| writable persistent userspace state | mutable files in a VM | **M12:** writable ramfs layer over read-only virtio-blk ext2 seed + block-backed `sync`/persistence demo |
| real self-hosted compile + run | compile a C program inside the guest and run it | **M13:** self-hosted C-subset compiler (`cc`) emits a native x86_64 ELF; `hello.c` compiled and executed inside the VM (`hello-from-m13`) |
| C subset / hosted stdio + diagnostics | real source features beyond hello | **M14:** `if/else/while/for`, comparisons, `+ - * / %`, function defs/calls with params + `return`, locals, global byte arrays, and string literals; hosted `puts/putchar/getchar` over real fd syscalls (`write/read/open/close`); compile errors report `file:line: col` caret diagnostics. Proven: `cat/grep/wc/tee`-style pipeline over the M12 writable ramfs (`wc: lines=2 words=5 bytes=30`, transformed output `ALPHA`, exact byte count). |
| preemptive multi-process scheduler | timer-driven preemption / SMP-ready run queues | **M16:** LAPIC timer-driven preemptive RR over a 256-slot run queue (tick/preempt counters); SMP is still parked (AP bring-up needs IST stacks). |
| ELF dynamic linking / PT_INTERP | run a real dynamically-linked Linux binary | **not started** — current loader is static `ET_EXEC` only |
| real guest networking / block-fs | TCP/IP + persistent writable disk | **not started** (virtio-net/block devices exist; no TCP/IP stack, no persistent block fs) |
| self-hosting | compile the OS inside the OS | **not started** (long-term) |

M1 proves the seL4-side mechanism. M2+ is the long tail: every Linux syscall
and device the userspace needs must be mapped onto a seL4 capability or a
userspace server.

## How to reproduce the M0 evidence

The log in `evidence/` was produced by:

```bash
# on a Linux host with the seL4 build deps installed:
./scripts/build-m0-image.sh        # clones sel4test + builds
./scripts/run-qemu-m0.sh build-m0  # boots qemu, captures serial
```

Both scripts are included so the result is independently reproducible.
