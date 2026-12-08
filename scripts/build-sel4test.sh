#!/usr/bin/env bash
# Reproduce the seL4test workspace used in this project.
# Requirements: git, python3, cmake, ninja, gcc/g++, and the kernel build
# dependencies (bison flex libelf-dev libdw-dev dwarves gawk protobuf-compiler
# or a protoc binary, python packages: pyyaml jinja2 pyelftools lxml ply
# typing_extensions protobuf).
set -euo pipefail
WORK="${WORK:-$PWD/sel4-work}"
mkdir -p "$WORK"
cd "$WORK"

# 1. repo tool (official launcher)
[ -x repo ] || { curl -sSL -o repo https://storage.googleapis.com/git-repo-downloads/repo; chmod +x repo; }

# 2. official seL4test manifest
[ -d .repo ] || ./repo init -u https://github.com/seL4/sel4test-manifest.git -b master
./repo sync -j"$(nproc)"

# 3. configure for x86_64 QEMU simulation
mkdir -p build && cd build
../init-build.sh -DPLATFORM=x86_64 -DSIMULATION=TRUE

# 4. compile
ninja

echo "built. Run the suite with: ./simulate"
