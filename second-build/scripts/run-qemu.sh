#!/usr/bin/env bash
# Run the second build in QEMU (build it first; see README.md).
set -euo pipefail
cd "$(dirname "$0")/.."
exec qemu-system-x86_64 \
  -cpu Nehalem,-vme,+pdpe1gb,-xsave,-xsaveopt,-xsavec,-fsgsbase,-invpcid,+syscall,+lm,enforce \
  -smp 1 -nographic -serial mon:stdio -m size=3G \
  -kernel kernel-x86_64-pc99 \
  -append "console=ttyS0 panic=-1 oops=panic nokaslr" \
  -initrd sel4test-driver-image-x86_64-pc99
