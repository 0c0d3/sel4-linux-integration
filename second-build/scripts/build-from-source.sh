#!/usr/bin/env bash
# Fetch the official seL4test source, apply this project's tests and compile.
# Usage: ./build-from-source.sh [workdir]
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
WORK="${1:-/tmp/sel4-work}"
mkdir -p "$WORK"
cd "$WORK"

# repo tool (official launcher)
[ -x repo ] || { curl -sSL -o repo https://storage.googleapis.com/git-repo-downloads/repo; chmod +x repo; }

# official manifest, pinned revision used for the first build
if [ ! -d .repo ]; then
  ./repo init -u https://github.com/seL4/sel4test-manifest.git -b master
  ./repo sync -j"$(nproc)"
fi

# copy this project's test sources into the tree
T="$WORK/projects/sel4test/apps/sel4test-tests/src/tests"
cp "$HERE"/src/tests/*.c "$T"/
cp "$HERE"/src/tests/exec_payload.h "$T"/

# configure and compile
mkdir -p build
cd build
../init-build.sh -DPLATFORM=x86_64 -DSIMULATION=TRUE
ninja

echo "build finished. Run the suite with: cd $WORK/build && ./simulate"
