#!/usr/bin/env bash
# Copy the tests into an existing seL4test workspace and run the full suite.
# Usage: ./install-tests-and-run.sh <sel4test-workdir>
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
DEST="${1:?usage: $0 <sel4test-workdir>}"
T="$DEST/projects/sel4test/apps/sel4test-tests/src/tests"
[ -d "$T" ] || { echo "not a seL4test workspace: $T"; exit 1; }
cp "$HERE"/src/tests/*.c "$T"/
cp "$HERE"/src/tests/exec_payload.h "$T"/
cd "$DEST/build"
cmake . >/dev/null
ninja
./simulate
