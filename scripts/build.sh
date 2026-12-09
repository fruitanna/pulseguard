#!/usr/bin/env bash
# build.sh — build PulseGuard for QNX 8.0 (x86_64) and stage the binaries
# into the mkqnximage project so `mkqnximage --build` picks them up.
# (bash is required: qnxsdp-env.sh refuses to be sourced from sh.)
#
# Usage: ./scripts/build.sh
# Requires: SDP 8.0 at /home/hatch/qnx800 and the license copy at
# ~/.qnx/license/licenses (see README.md if qcc reports no license).
set -e
cd "$(dirname "$0")/.."
. /home/hatch/qnx800/qnxsdp-env.sh
make
cp -v build/pulseguard build/pg_demo \
    "$HOME/workspace/qnx-hackathon/vm2/local/root/"
echo "build.sh: binaries staged in vm2/local/root/ — run:"
echo "  cd ~/workspace/qnx-hackathon/vm2 && mkqnximage --build"
