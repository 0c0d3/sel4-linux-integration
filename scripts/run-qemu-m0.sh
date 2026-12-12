#!/usr/bin/env bash
# Run the seL4test M0 image under QEMU and capture a console log.
#
# Usage:
#   ./scripts/run-qemu-m0.sh <build-dir> [log-file]
#
# Then type `M0_SPAWN` at the sel4test shell to run the Milestone-0 demo.
set -euo pipefail

BUILD_DIR="${1:-}"
LOG="${2:-}"
if [ -z "$BUILD_DIR" ]; then
  echo "Usage: $0 <build-dir> [log-file]" >&2
  exit 2
fi

KERNEL="$BUILD_DIR/images/kernel-x86_64-pc99"
IMAGE="$BUILD_DIR/images/sel4test-driver-image-x86_64-pc99"
for f in "$KERNEL" "$IMAGE"; do
  if [ ! -f "$f" ]; then
    echo "error: missing $f (build first)" >&2
    exit 1
  fi
done

QEMU=(qemu-system-x86_64
  -cpu Nehalem,-vme,+pdpe1gb,-xsave,-xsaveopt,-xsavec,-fsgsbase,-invpcid,enforce
  -nographic -serial mon:stdio -m size=512M
  -kernel "$KERNEL" -initrd "$IMAGE"
)

echo "==> Launching: ${QEMU[*]}"
echo "==> Type 'M0_SPAWN' at the shell to run the milestone test."
if [ -n "$LOG" ]; then
  mkdir -p "$(dirname "$LOG")"
  "${QEMU[@]}" | tee "$LOG"
else
  exec "${QEMU[@]}"
fi
