# Tests

All tests live in `src/tests/` and are added to the official seL4test suite
(`sel4test-tests`). Each one is a `DEFINE_TEST` executed in QEMU x86_64.

## Personality tests

| Test | What it demonstrates | seL4 mechanism |
|---|---|---|
| LMMAP0001 | mmap: map, use, unmap a page | UntypedRetype -> Frame + VSpace Map |
| LPIPE0001 | pipe: shared memory + handshake | shared Frame + Notification |
| LSKTP0001 | socketpair, bidirectional | two Endpoints + Send/Recv |
| LSOCK0001 | socket request/response | Endpoint + message registers |
| LPROC0001 | fork/exec + wait | new Process (CSpace/VSpace/ELF) |
| LEPOL0001 | epoll: multiplex two sources | Endpoint + badges |
| LVFS0001 | VFS: fd table, pipe, memfile, errno |
| EPOLL0001 | epoll add/del/wait, level-triggered |
| LSHM0001 | POSIX shm between two processes | `vspace_share_mem` |
| TCP0001 | TCP-like: accept by badge, full-duplex stream + checksum |
| EXEC0001 | exec of an embedded ELF in a new process |

## Driver tests

| Test | What it demonstrates |
|---|---|
| DMA0001 | DMA manager: alloc/free, uncached, bounce buffer, validation |
| IRQ0001 | IRQ 4 (COM1) delivered to a notification, acked, badged |
| PCICONF0001 | PCI bus 0 enumeration through IOPort caps |
| RTCCMOS001 | CMOS date/time with BCD conversion and range checks |
| ATA0001 | ATA PIO IDENTIFY + MBR sector read with bounded polling |
| NET0001 | Ethernet/ARP/IPv4/UDP parser with error cases |
| FB0001 | PCI VGA discovery and uncached MMIO mapping |
| PIT0001 | PIT channel 2 one-shot, read-back, counter check |
| NIC0001 | NIC detection, BAR0 uncached mapping, MAC read |

## Running

See [Build and run](Build-and-Run). The full suite ends with:

```
Test suite passed. 144 tests passed. 59 tests disabled.
All is well in the universe
```
