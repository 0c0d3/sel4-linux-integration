# Pending personality tests

These tests exercise POSIX calls that the seL4test userspace environment does
not implement yet.

## Promoted to `src/tests/` (shim-backed, host-smoke-verified)

The following were reworked to use the in-memory `posix_shim.h` (no real
POSIX/kernel services) and moved to `../tests/`:

- `read_personality.c`, `lseek_personality.c`, `stat_personality.c`
- `openat_personality.c`, `write_personality.c`, `close_personality.c` (rewritten to shim)
- `socket_personality.c`, `bind_personality.c`, `poll_personality.c`
- `ioctl_personality.c` (uses shim FIONREAD/TIOCGWINSZ)

Verification status: **host shim smoke test passed** (`evidence/posix-shim-smoke.log`,
logic-only; compiles and runs with host gcc). **Not yet boot-verified on
seL4/QEMU** in this workspace (no seL4 build toolchain/image rebuild was
performed here). To verify on seL4, integrate into an sel4test workspace and
run under QEMU, then capture the serial log under `evidence/`.

## Still pending (need real process/signal semantics)

| Test | Missing primitive |
|---|---|
| `fork_personality.c`, `wait_personality.c`, `signal_personality.c` | process creation, `waitpid`, signal delivery |

These cannot be honestly shimmed as real fork/signal semantics; they remain
pending until a userspace process/signal server exists on seL4.
