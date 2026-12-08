#!/usr/bin/env bash
# Copy the personality/driver tests into a seL4test workspace and run the suite.
# Usage: ./install-tests.sh /path/to/sel4-work
set -euo pipefail
DEST="${1:?uso: $0 /path/to/sel4-work}"
SRC="$(cd "$(dirname "$0")/.." && pwd)/src/tests"
T="$DEST/projects/sel4test/apps/sel4test-tests/src/tests"
[ -d "$T" ] || { echo "no existe $T"; exit 1; }
cp "$SRC"/*.c "$T"/
cp "$SRC/exec_payload.h" "$T"/
cd "$DEST/build"
cmake . >/dev/null
ninja
./simulate
