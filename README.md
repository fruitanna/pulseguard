# PulseGuard

**QNX Global Hackathon 2026 entry** — a QNX-native deadline guardian for
periodic real-time tasks (category: Robotics & Medical; also targeting the
*Best Use of QNX-specific Technologies* bonus award).

PulseGuard is a QNX **resource manager** registered at `/dev/pulseguard`.
Periodic tasks (e.g. a 10 ms robotics / medical control loop) register
their period, deadline and overrun policy with a native QNX `devctl()`
— a `MsgSend()` under the hood — and report one heartbeat per completed
iteration. The guardian watches every task with a 1 ms `timer`+`pulse`,
measures jitter with the monotonic clock, and when a task overruns its
deadline it acts **within ~1 ms of the deadline passing**: it logs the
event and, per the task's policy, demotes the task's scheduling
priority (bounded, once per miss episode) or restarts it. The deadline
clock arms on each task's first heartbeat, and the guardian itself runs
at priority 21 — above every task it guards — so a busy-spinning faulty
task can never starve the monitor.

Everything it leans on is QNX-specific: resource managers, native message
passing, pulses, and real-time scheduling — the exact mechanisms the
hackathon's bonus award calls out.

## Layout

```
pulseguard/
  README.md            this file
  DESIGN.md            architecture, protocol, policies
  LICENSE              MIT
  WORKLOG.md           build/test log (what was done, evidence, what's next)
  Makefile             host-side cross-compile (qcc)
  scripts/
    build.sh           build + stage binaries into the mkqnximage project
    run-qemu.sh        boot the image under QEMU, serial log to file
  src/
    pg_common.h        shared protocol: structs + devctl commands
    pulseguard.c       the guardian server (resource manager + monitor)
    pg_client.h/.c     client library (register / heartbeat / stats)
    pg_demo.c          demo control task (10 ms loop, optional fault injection)
```

## Build (host: Ubuntu 24.04, QNX SDP 8.0)

Prerequisites (already in place on the dev VM):

- QNX SDP 8.0 installed at `/home/hatch/qnx800`
  (QNX Everywhere non-commercial licence, deployed via QNX Software Center)
- the licence copy at `/home/hatch/.qnx/license/licenses` — if `qcc`
  reports `You don't have a valid license for this product`, copy it
  from the QSC location (`/root/.qnx/license/licenses`, read-only copy,
  do not move the original). See `../GATE_LOG.md` for the full story.

```sh
source /home/hatch/qnx800/qnxsdp-env.sh   # every new shell
cd pulseguard
make            # -> build/pulseguard  build/pg_demo  (QNX x86-64 ELF)
```

## Run (QEMU x86_64, TCG + icount)

The demo is injected into the QEMU image built by `mkqnximage`
(project in `../vm2`; options already persisted there) and runs
automatically at guest startup via `post_start.custom`:

```sh
./scripts/build.sh                       # build + stage binaries
cd ../vm2 && mkqnximage --build          # rebuild ifs.bin + disk-qemu
./scripts/run-qemu.sh                    # or: ../pulseguard/scripts/run-qemu.sh
```

QEMU conditions (from the Day-0 gate — do not change):

- `-machine pc` — **not** q35: the image's `devb-eide` only works with
  PIIX IDE; q35 finds no EIDE interface and the disk never mounts.
- 512 MB guest RAM, 1 vCPU, TCG (this host has no `/dev/kvm`).

At boot the guest runs a two-phase demo and prints the results on the
serial console:

1. **Phase A — clean run.** Two 50 ms loops run concurrently for 60
   iterations: `pump-loop` (priority 9, LOG_ONLY — the healthy
   bystander) and `ctrl-loop` (priority 10, DEMOTE with floor 5),
   each with a 300 ms deadline. No faults: expect 0 misses.
2. **Phase B — fault injection.** Same two loops, 160 iterations, but
   `ctrl-loop` now **busy-stalls 600 ms every 40 iterations** (it
   burns CPU instead of sleeping). The first stall starves the
   bystander — it misses its own deadline once (the cascade).
   PulseGuard flags the offender's miss, demotes `ctrl-loop` 10 → 5,
   and from then on `pump-loop` preempts every stall: it does not
   miss again while the offender keeps faulting and keeps being
   flagged (further demotions are skipped — it is already at its
   floor of 5).

The scenario timing is scaled up from the 10 ms design point so the
emulator's noise floor (see *Honest measurement notes*) cannot
pollute the contrast; QEMU runs with `-icount shift=1`
(deterministic virtual time) for the same reason. Detection latency
at the strict 10 ms design point was measured separately on Day-1
(868 µs, wall-clock mode).

Look for these marker lines in the serial log:

```
PULSEGUARD: server up, listening on /dev/pulseguard (monitor tick 1 ms, max 32 tasks, server prio 21)
PULSEGUARD: REGISTER id=.. name=ctrl-loop pid=... period=50ms deadline=300ms policy=DEMOTE demote_floor=5
PG_DEMO: iter=20 ... win_max_jitter_us=...        (per-20-iteration window max)
PULSEGUARD: DEADLINE MISS id=.. name=ctrl-loop ... overrun_us=... policy=DEMOTE
PULSEGUARD: DEMOTE id=.. pid=... prio 10 -> 5
PULSEGUARD: DEMOTE SKIPPED id=.. pid=... prio 5 already at floor 5
PULSEGUARD: RECOVERED id=.. name=ctrl-loop ...
PG_DEMO: done iterations=160 heartbeats=160 misses=... max_jitter_us=...
```

## Honest measurement notes

All development and measurements were done on QNX 8.0 (x86_64) under
QEMU (TCG emulation, 1 vCPU, 512 MB) on a shared host. QEMU is an
officially supported QNX target, but emulation adds scheduling jitter
that real hardware does not have: with a strict deadline equal to the
period, the emulator's noise floor alone produced ~3.6% spurious
misses (Day-1). On this shared build host, guest-observed
wall-clock stalls of up to ~660 ms were measured under load, so the
recorded demo runs under QEMU icount (deterministic virtual time:
guest time advances only as the guest executes) with a 300 ms
deadline that absorbs the residual emulator noise (worst clean-run
jitter measured: ~83 ms) while the 600 ms injected stall still
dwarfs it. The detection/demotion path is identical on real
hardware, where variance is expected to be lower. Numbers in the
submission are reported exactly as measured, each with its
configuration.

## Demo task options

```sh
pg_demo [--iterations N] [--period MS] [--deadline MS]
        [--policy log|demote|restart] [--miss-at N] [--name NAME]
        [--prio N] [--miss-every N] [--stall-ms N] [--busy-stall]
        [--demote-floor N] [--report-every N]
# defaults: iterations=500 period=10 deadline=10 policy=demote
```

## Status

Day-1 (2026-12-08): resource manager, client library and demo task
built and QEMU-verified (868 µs detection of an injected 30 ms stall
in the strict 10 ms/10 ms configuration). Day-2: demo hardening —
armed deadline clock, bounded demotion, guardian priority, busy-stall
fault model with a bystander task, windowed jitter stats — plus the
two-phase demo above, recorded end-to-end (clean phase: 0 misses;
fault phase: bystander starved to a 542 ms jitter spike and one miss
before the demotion, no misses after it). See `WORKLOG.md` for the
full evidence trail. Submission deadline: **2026-12-15 14:00 ET**.

## License

MIT — see `LICENSE`.
