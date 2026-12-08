# Pending personality tests

These tests exercise POSIX calls that the seL4test userspace environment does
not implement yet. They compile, but fail at runtime in QEMU:

| Test | Missing primitive |
|---|---|
| `read_personality.c`, `lseek_personality.c`, `stat_personality.c` | real file descriptors / VFS-backed files |
| `fork_personality.c`, `wait_personality.c`, `signal_personality.c` | process creation, `waitpid`, signal delivery |
| `socket_personality.c`, `bind_personality.c`, `poll_personality.c` | socket stack and `poll` |
| `ioctl_personality.c` | device-backed `ioctl` (only the mock dispatcher passes) |

Verified on 2026-12-08 by building them into the seL4test tree and running the
suite in QEMU (x86_64): they fail at the first assertion that needs the real
kernel service, e.g. `kill(getpid(), 0)` returns -1.

They stay here as the specification of the next personality servers to
implement (process server, socket server, VFS). Once the corresponding server
exists in userspace on seL4, move the test back to `src/tests/` and add it to
`tests-new.txt`.
