# seL4 Linux-personality (M0/M1 skeleton)

A minimal, auditable **Linux ABI personality** that runs a real static Linux
ELF binary on top of the **seL4 microkernel** (x86_64, QEMU) — no Linux kernel,
no Linux VM. The guest binary issues Linux syscalls; the personality translates
them to seL4 invocations.

This is the M0/M1 slice of the `lfs-on-sel4` plan (see `docs/`): enough to boot
a static `hello` ELF that writes to the serial console and exits cleanly.

## What this is (and is not)

- **Is:** a freestanding seL4 root-task that loads an ELF64 and handles a small
  Linux syscall subset (`write`, `brk`/`mmap`-brk, `exit_group`, `arch_prctl`
  stubs) so a real, statically-linked Linux x86_64 binary runs.
- **Is not:** a Linux kernel, a POSIX-complete libc, or a multi-process OS.
  Filesystem, networking, drivers beyond serial, and dynamic linking come in
  later milestones (the seL4 virtio drivers + a real VFS layer).

## Layout

```
src/personality/   linux_syscall.h/c  — Linux x86_64 syscall decode + dispatch
                   elf_loader.h/c     — minimal ELF64 PT_LOAD loader
src/runtime/       guest_process.c    — seL4 VSpace/TCB setup + fault/syscall loop
                   main.c             — seL4 root-task entrypoint
src/guest/         hello.S            — tiny static Linux ELF (no libc) for M0
scripts/           build-m0-image.sh  — builds a bootable seL4+rootserver image
                   run-qemu-m0.sh     — boots it under qemu-system-x86_64
docs/              STATUS.md          — milestone status / evidence
```

## Build (host, reproduces the image)

Prereqs: `repo`, `cmake`, `ninja`, `gcc-multilib` (or a cross x86_64-linux-gnu
toolchain), `python3` (+ `pip install sel4-deps camkes-deps`), `qemu-system-x86`.

```sh
# 1. fetch seL4 + sel4test (pinned manifest)
mkdir -p ~/sel4test && cd ~/sel4test
repo init -u https://github.com/seL4/sel4test-manifest.git
repo sync

# 2. drop this personality in as an sel4test app
ln -s /path/to/this/repo/src/linux-personality projects/sel4test/apps/linux-personality

# 3. configure + build (x86_64, simulation)
mkdir -p build && cd build
../init-build.sh -DPLATFORM=x86_64 -DSIMULATION=TRUE -DLibSel4TestPrinterRegex=LINUX-COMPAT
ninja

# 4. run
./simulate
```

`run-qemu-m0.sh` wraps the simulate step and captures serial output to
`evidence/boot.log`.

## The demo (M0)

The guest (`src/guest/hello.S`) issues Linux syscalls directly:

```
write(1, "Hello from Linux-on-seL4!\n", 26)
exit(0)
```

The personality's fault handler decodes the syscall, performs the write via the
seL4 debug putchar / serial path, and stops the guest cleanly. The boot log shows
the banner and a clean exit — proof the Linux syscall ABI is being served by our
seL4 personality, not by Linux.

## Status / honest gaps

See [`docs/STATUS.md`](docs/STATUS.md). Headline: M0 (this repo) is a working,
bootable proof of the syscall-personality path. It is **not** a full Linux: no
dynamic linker, no fork/exec, no /proc, no drivers beyond serial, no real
network storage — those are M1+ (tracked there).

## License

MIT (this glue code). seL4 and its tools are under their own upstream licenses.
