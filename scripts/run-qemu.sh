#!/bin/sh
# run-qemu.sh — boot the PulseGuard QEMU image and capture the serial log
#
# Usage: ./scripts/run-qemu.sh [serial-log-path]
# Defaults: serial log -> vm2/serial-pulseguard.log
#
# Guest conditions (from the Day-0 gate, GATE_LOG.md):
#   -machine pc (NOT q35: the image's devb-eide only works with PIIX IDE)
#   512 MB guest RAM, 1 vCPU, TCG (no /dev/kvm on this host)
#   -icount shift=1: deterministic virtual time. On a shared host the
#   emulator's wall-clock timing is polluted by other tenants (guest-
#   observed stalls up to ~660 ms were measured); icount advances
#   guest time only as the guest executes, preserving the guest's own
#   timing relationships. This is the configuration that produced the
#   submitted Day-2 logs (see WORKLOG).
# The script runs QEMU in the foreground; stop it with Ctrl-C once the
# serial log shows "PULSEGUARD DAY-2 DEMO COMPLETE" (or use timeout).
# QEMU binary: qemu-system-x86_64 from PATH; set QEMU_BIN to override
# (the dev VM sometimes loses the system package in a restart — see
# WORKLOG Day-2 for the extracted-cache fallback at ~/qemu-local/qemu.sh).
set -e
VM2="$HOME/workspace/qnx-hackathon/vm2"
LOG="${1:-$VM2/serial-pulseguard.log}"
QEMU_BIN="${QEMU_BIN:-qemu-system-x86_64}"
cd "$VM2"
exec "$QEMU_BIN" \
    -machine pc \
    -m 512 -smp 1 -cpu max \
    -icount shift=1 \
    -kernel output/ifs.bin \
    -drive file=output/disk-qemu,if=ide,format=raw \
    -netdev user,id=net0 -device e1000,netdev=net0 \
    -serial "file:$LOG" \
    -display none
