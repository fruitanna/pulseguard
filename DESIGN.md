# PulseGuard — DESIGN

QNX Global Hackathon 2026. Target: QNX SDP 8.0, x86_64 (QEMU for the
demo; the code is target-independent). Status: Day-1 skeleton
QEMU-verified; Day-2 added the demo-hardening changes below (armed
deadline clock, bounded demotion, guardian priority, busy-stall fault
model, windowed jitter stats). See WORKLOG.md for what is proven vs.
planned.

## Problem

In robotics / medical control loops a periodic task that silently
overruns its deadline is worse than one that fails loudly: the
controller keeps acting on stale state. QNX gives us the primitives
to catch this in the OS itself — a resource manager, native message
passing, pulses, and real-time scheduling — so PulseGuard puts the
watchdog in the microkernel's own idiom instead of bolting it on in
userspace with polling and shared memory.

## Architecture

```
  +------------------+   devctl() = MsgSend()   +---------------------+
  |  pg_demo (task)  | -----------------------> | pulseguard (server) |
  |  10 ms loop      |   REGISTER / HEARTBEAT  |  /dev/pulseguard    |
  |  pg_client lib   | <----------------------- |  resmgr + dispatch  |
  +------------------+   reply = MsgReply()    |  monitor thread     |
                                            |  1 ms timer + pulse |
                                            +----------+----------+
                                                       | deadline miss
                                              +--------+---------+
                                              | policy:          |
                                              | LOG_ONLY         |
                                              | DEMOTE (prio -5) |
                                              | RESTART (SIGTERM)|
                                              +------------------+
```

### Server (`src/pulseguard.c`)

Two threads:

1. **Dispatch thread** — the classic resource-manager loop from the
   QNX library reference (`dispatch_create` → `resmgr_attach` at
   `/dev/pulseguard`, `_FTYPE_ANY` → `resmgr_context_alloc` →
   `resmgr_block` / `resmgr_handler` forever). Only `io_devctl` is
   overridden; open/close/read/write use the `iofunc_*_default`
   handlers. The device node is world-readable/writable (`S_IFNAM |
   0666`) so any task can register.
2. **Monitor thread** — its own `ChannelCreate` + `timer_create`
   (`CLOCK_MONOTONIC`, `SIGEV_PULSE_INIT`, 1 ms period). On every
   pulse it scans the task table: any task whose `next_deadline_ns`
   has passed without a heartbeat is a miss. Tick = 1 ms, so a miss
   is detected within ~1 ms of the deadline passing — well within one
   period for any period ≥ a few ms.

Both threads run at **priority 21** (the server raises its own
priority at startup; the monitor thread inherits it). The guardian
therefore sits above every task it guards (the demo tasks run at
10 and 9): with QNX fixed-priority preemptive scheduling, a
busy-spinning faulty task can never delay the monitor or the
dispatch loop, so detection latency stays bounded exactly when it
matters most.

**Arming (Day-2).** Registration does not start the deadline clock.
The clock arms on the task's *first heartbeat*: the interval between
registration and the first heartbeat includes client startup time,
and arming at registration produced a spurious miss on almost every
task (observed on Day-1).

The task table (max 32 tasks) is guarded by one mutex shared by both
threads. All timestamps use `CLOCK_MONOTONIC` (`clock_gettime`), so
wall-clock changes cannot fake a miss or hide one.

### Protocol (`src/pg_common.h`)

All four operations are `devctl()`s in the `_DCMD_MISC` class (the
class QNX reserves for non-QNX devctls), one per operation:

| devctl | request (client → server) | reply (server → client) |
|---|---|---|
| `PG_DCMD_REGISTER` | `pg_register_req_t` {name, period_ms, deadline_ms, policy, demote_floor} | `pg_register_reply_t` {id} |
| `PG_DCMD_HEARTBEAT` | task id (`uint32_t`) | `pg_stats_t` snapshot |
| `PG_DCMD_STATS` | task id | `pg_stats_t` snapshot |
| `PG_DCMD_DEREGISTER` | task id | — |

The devctl data buffer is shared for request and reply (the reply
overwrites the head of the buffer), so the client passes a buffer
sized to the larger of the two. The server takes the client's pid
from `ctp->info.pid` — the client cannot lie about who it is.

`pg_stats_t` carries `hb_count`, `miss_count`, `max_jitter_us` (worst
`heartbeat_time − expected_time`, signed: negative = early),
`last_jitter_us`, and a `missed` flag (1 = currently past deadline).

### Overrun policies

Chosen per task at registration:

- **LOG_ONLY** — record the miss in the server log, nothing else.
  For tasks whose recovery is someone else's job.
- **DEMOTE** — log + lower the task's scheduling priority by 5
  (`sched_getparam` / `sched_setparam`). Demotion is *bounded*: each
  task registers a `demote_floor` (default 1) and is never demoted
  below it, and demotion happens at most once per miss episode (the
  `missed` flag suppresses re-firing until the task recovers). The
  demo uses a floor of 5: one demotion (10 → 5) moves the offender
  below the healthy bystander (9) and it stays there — containment,
  not a death spiral. A demote failure is logged, never fatal.
- **RESTART** — log + `SIGTERM` the task. Day-1 stops here:
  automatic respawn (re-launching the task binary with its original
  arguments) is Day-2 work; the server already logs the intent so
  the demo can show the full detection path.

A miss is flagged once per deadline crossing (`missed` flag), not
once per tick, so a task stalled for hundreds of ms produces exactly
one `DEADLINE MISS` line. When the task heartbeats again the server
logs `RECOVERED` with the running totals.

### Client library (`src/pg_client.{h,c}`)

`pg_open` / `pg_register` / `pg_heartbeat` / `pg_stats` /
`pg_deregister` / `pg_close` — thin wrappers over `open()` and
`devctl()`. No threads, no global state; a task links it in and
calls `pg_heartbeat()` once per loop iteration.

### Demo task (`src/pg_demo.c`)

A 10 ms periodic loop (absolute-time `clock_nanosleep`,
`TIMER_ABSTIME`, so a slow iteration does not drift the phase).
Each iteration does a small fixed unit of work and heartbeats.
`--miss-at N` injects one stall before the heartbeat at iteration N
to prove detection; `--miss-every N` repeats it. The stall is a
sleep by default; `--busy-stall` burns CPU instead, modelling a
runaway task that starves lower-priority work until PulseGuard
demotes it (`--prio`, `--stall-ms`, `--demote-floor`,
`--report-every` complete the scenario controls). Progress is
printed every N iterations (default 100), including a *windowed*
max jitter (reset at every print) so recovery after a fault is
visible instead of being hidden inside a cumulative max; a final
line summarises heartbeats / misses / max jitter.

The Day-2 demo runs two tasks concurrently: `ctrl-loop` (priority
10, DEMOTE, floor 5 — the offender) and `pump-loop` (priority 9,
LOG_ONLY — the healthy bystander), both at a 50 ms period with a
300 ms deadline, under QEMU icount (deterministic virtual time —
see the README's honest measurement notes for why). Phase A runs
both clean (60 iterations, 0 misses measured). Phase B (160
iterations) makes `ctrl-loop` busy-stall 600 ms every 40
iterations: the first stall starves the bystander into its only
miss of the run (jitter spike 540 ms); after the demotion to 5 the
bystander preempts every later stall and does not miss again,
while the offender keeps faulting and keeps being flagged
(demotions after the first are skipped at the floor). Full numbers:
`serial-day2-final.log`.

## What is deliberately NOT in scope

- **Respawn for RESTART** (SIGTERM only).
- **Latency histogram / dashboard** — stats are per-task scalars
  plus the windowed max jitter in the demo's progress lines.
- **Multi-client stress** — two concurrent demo tasks; the table
  holds 32.
- **Adaptive Partitioning integration** — PulseGuard's policies
  compose with QNX adaptive partitioning (a demoted task could
  additionally be confined to a partition budget), but the demo
  does not configure partitions; see the submission description's
  "What's next".

## API verification note

Every QNX API used was checked against the installed SDP 8.0 headers
and library reference under `/home/hatch/qnx800/target/qnx` during
Day-1 (not from memory): `resmgr_attach` (dispatch.h:100 + lib_ref
example), `iofunc_devctl_default`, `devctl()` / `_DEVCTL_DATA` /
`_RESMGR_PTR` / `_RESMGR_ERRNO`, `timer_create` /
`SIGEV_PULSE_INIT`, `sched_setparam`, `clock_nanosleep`.
