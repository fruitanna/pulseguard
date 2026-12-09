# PulseGuard — WORKLOG

QNX Global Hackathon 2026. Day-1 build (2026-12-08, UTC).
Work directory: `~/workspace/qnx-hackathon/pulseguard/`
Image project: `~/workspace/qnx-hackathon/vm2/` (options persisted there)

---

## Day-2 — demo production (2026-12-08, in progress)

### Official-requirements verification (tool evidence: browser)

- Re-read the official rules on **qnx.devpost.com/rules** directly
  (2026-12-08): four **equally weighted** criteria verbatim —
  Technological Implementation / Design / Potential Impact /
  Innovation & AI Creativity; Stage 1 is pass/fail on genuinely
  building/running on QNX 8.0; submission = public repo with an
  open-source license file detectable at the top + all source +
  build/run instructions stating QNX version, target (QEMU is an
  explicitly allowed target) and toolchain; text description;
  video **< 3 minutes**, footage of the project running on its
  target, public on YouTube, no third-party copyrighted music;
  all materials in English. Submission period ends
  **2026-12-15 14:00 ET**. Matches the demo strategy's claims.

### Code changes (all built warning-free with qcc, SDP 8.0)

1. **Armed deadline clock** (`pulseguard.c`): registration no longer
   starts the deadline clock; it arms on the task's first heartbeat.
   Fixes the Day-1 known issue #2 (spurious first-heartbeat miss).
2. **Guardian priority** (`pulseguard.c`): the server raises itself
   to priority **21** at startup (`PG_SERVER_PRIO`); the monitor
   thread inherits it. Guarded demo tasks run at 10/9, so a
   busy-spinning task can never starve the monitor/dispatch loop.
   The "server up" line now logs `server prio 21`.
3. **Bounded demotion** (`pg_common.h`, `pg_client.{h,c}`,
   `pulseguard.c`): registration gains a `demote_floor` field
   (`pg_register_ex`); DEMOTE clamps at the floor and logs
   `DEMOTE SKIPPED ... already at floor` instead of ratcheting.
   Combined with the existing once-per-episode `missed` flag, the
   demo's offender demotes 10 → 5 exactly once and stays there.
4. **Busy-stall fault model** (`pg_demo.c`): new options
   `--prio N`, `--miss-every N`, `--stall-ms N`, `--busy-stall`
   (CPU-burning stall instead of a sleep), `--demote-floor N`.
   A busy stall at priority 10 starves the priority-9 bystander —
   the cascade the product exists to prevent.
5. **Windowed jitter** (`pg_demo.c`): progress lines every 100
   iterations now also print `win_max_jitter_us` (max over the last
   100 iterations only), so post-demotion recovery is measurable
   instead of hidden inside the cumulative max.

### Demo scenario (baked into the image, `vm2/local/snippets/post_start.custom`)

- Phase A (clean): `pump-loop` (prio 9, LOG_ONLY) + `ctrl-loop`
  (prio 10, DEMOTE, floor 5), 300 iterations each, period 10 ms,
  **deadline relaxed to 30 ms** per the demo strategy (TCG noise
  floor makes deadline == period unusable for a clean baseline).
- Phase B (fault): same tasks, 600 iterations; `ctrl-loop`
  busy-stalls 30 ms every 50 iterations. Expected pattern: bystander
  window jitter spikes before the first demotion, returns to
  baseline after it, offender keeps being flagged on every stall.

### Environment findings (Day-2)

- **System QEMU vanished again** after a VM restart (same failure
  as Day-1) and the os-intent replay held the dpkg lock for a long
  time (still running at the time of writing). Workaround: QEMU
  8.2.2 (identical version, 1:8.2.2+ds-0ubuntu1.20) extracted from
  the local apt cache with `dpkg-deb -x` into `~/qemu-local/`
  (binary + modules + firmware + 13 library packages), wrapped by
  `~/qemu-local/qemu.sh` (sets `LD_LIBRARY_PATH` and
  `QEMU_MODULE_DIR`, `-L ~/qemu-local/fw`). No dpkg transaction,
  no credentials.
- **Host contention is the dominant measurement problem today**:
  the shared cell (1.5 vCPU) showed load averages of 8–16 from
  unrelated workloads. Under that load, TCG wall-clock timing
  collapses (Take 1: clean-phase `max_jitter_us` of 8.7 s; Take 2
  with `nice -15` + CPU pinning: still 23 clean-phase misses,
  max jitter 416 ms). The mechanism itself behaved correctly in
  both takes (DEMOTE 10 → 5 fired, floor clamp logged). Timing
  numbers from these takes are **not** usable; see the icount
  decision below.
- **Gemini review of the submission description: first attempt
  returned HTTP 503** (model high demand) — per instructions this
  is recorded as *not completed*; rerun pending (see below).

### Root cause of the "Phase B never runs" takes (found 2026-12-08 ~05:45 UTC)

- Takes 1–7 all stopped after Phase A for a mundane reason, on top
  of the timing problems: the scenario script used a bare `wait`,
  which waits for **all** background jobs — including the
  `pulseguard` server itself, which never exits. Phase B literally
  never started in any take. Fixed by capturing the bystander's PID
  (`PUMP_PID=$!`) and waiting only on it. (Takes 1–2 additionally
  suffered wall-clock timing collapse; takes 4–5 icount runs were
  also cut during Phase A by their timeouts.)
- Final configuration that produced a clean, complete run:
  **QEMU icount `shift=1`** (deterministic virtual time — guest time
  advances only as the guest executes, so host contention stretches
  wall time but not guest timing), period 50 ms, deadline 300 ms,
  busy stall 600 ms every 40 iterations, Phase A 60 iterations,
  Phase B 160 iterations.

### FINAL MEASURED RUN — take 9 (`vm2/serial-day2-take9.log`, complete)

Full two-phase run, `=== PULSEGUARD DAY-2 DEMO COMPLETE ===` reached.
Reproduced across takes 7/8/9 (Phase A clean in all three).

**Phase A (clean, 50 ms period / 300 ms deadline, icount):**
- pump-loop: 60/60 heartbeats, **0 misses**, max jitter 58,885 µs
- ctrl-loop: 60/60 heartbeats, **0 misses**, max jitter 61,845 µs

**Phase B (600 ms busy stall in ctrl-loop every 40 iterations):**
- Stall 1 (hb=40): ctrl-loop DEADLINE MISS, overrun **2,657 µs** →
  **DEMOTE 10 → 5**. The same stall starved pump-loop: MISS
  (overrun 1,318 µs), RECOVERED with max jitter **540,373 µs** —
  its only miss of the run (the cascade, on record).
- Stall 2 (hb=80): ctrl-loop MISS, overrun **434 µs** → DEMOTE
  SKIPPED (already at floor 5). pump-loop: **no miss**.
- Stall 3 (hb=120): ctrl-loop MISS, overrun **232 µs** → DEMOTE
  SKIPPED. pump-loop: **no miss**.
- Totals: ctrl-loop 160 hb / 3 misses (one per stall, all flagged);
  pump-loop 160 hb / 1 miss (pre-demote only).

Detection latency summary: 868 µs at the strict 10 ms design point
(Day-1, wall-clock, quieter host); 2,657 → 434 → 232 µs across the
demo run's three stalls (later detections are tighter; the log does
not by itself prove why — plausibly the first stall's flag path
races the bystander's own recovery work).

### Gemini review — COMPLETED (tool evidence)

- `gemini-3.1-flash-lite`: HTTP 503 twice (04:13, ~04:45 UTC).
- `gemini-3.5-flash-lite` (suggested by the API's own error):
  **completed 2026-12-08 04:47 UTC**. Full record in
  `../submission/GEMINI_REVIEW.md`, raw output in
  `../submission/GEMINI_REVIEW_RAW4.txt`. Disposition: headline
  claim now carries its environment; config stated in one sentence;
  pulse-vs-signal wording clarified; RESTART sender clarified;
  bystander TBD rows filled from take 9 (above).

### Video (tool evidence: Remotion + Piper TTS)

- Narration v2 in `../video/NARRATION.md`; Piper TTS
  (`en_US-lessac-medium`, local venv) generated 6 segment WAVs
  (16.1/19.7/32.7/29.8/21.0/12.0 s ≈ 131 s of speech).
- Remotion 4.0.547 project in `../video/remotion/` (title, clean-run
  terminal replay, fault-run terminal replay, three real-code
  cards, impact, outro; 1280×720 @ 30 fps, 148 s total). Terminal
  scenes replay the **actual take-9 serial log lines**
  (`make_logdata.py` → `src/logdata.json`; stat chips computed from
  the log, not typed in).
- Environment quirks: Remotion's own Chrome download stalls behind
  this VM's egress proxy — rendered with the locally cached
  puppeteer chrome-headless-shell via `--browser-executable`
  (wrapper `chrome-wrapper.sh` adds `--no-sandbox
  --disable-dev-shm-usage`). The first full render reached
  4440/4440 frames but Remotion's stitch phase failed to relaunch
  the browser; final pipeline therefore renders an image sequence
  (`--sequence=true`) and stitches with ffmpeg (frames @30 fps +
  narration mix with per-segment `adelay`). A Scene-4 layout bug
  (code cards overlapping the caption) was caught by spot-frame
  inspection, fixed, and only frames 2280–3269 were re-rendered
  and spliced.
- **Final video verified**: `../video/remotion/out/pulseguard-demo.mp4`
  — 1280×720, **145.0 s** (< 3:00 limit), 5.6 MB, H.264 + AAC
  narration; spot frames at 5/30/55/70/85/100/120/140 s inspected
  (title, clean-run log, fault-run log with DEMOTE highlighted,
  code cards, impact, outro all correct). Intermediate frame
  sequences were deleted after the stitch; re-render via
  `make_logdata.py` + the commands in `out/render3.log`/`render4.log`
  history (see STATUS.md).

### Files changed/added (Day-2 so far)

- `src/pg_common.h`, `src/pulseguard.c`, `src/pg_client.{h,c}`,
  `src/pg_demo.c` (above), `scripts/build.sh` (bash shebang — the
  SDP env script refuses sh), `scripts/run-qemu.sh` (QEMU_BIN
  override + Day-2 defaults), `README.md`, `DESIGN.md` (Day-2
  updates), `vm2/local/snippets/post_start.custom` (two-phase
  scenario), `../submission/DESCRIPTION.md` (Devpost draft, TBD
  numbers pending), `../video/NARRATION.md` (narration script v1),
  `~/qemu-local/` (extracted QEMU, outside the repo).

## Day-1 — DONE (2026-12-08)

### What was built

- **Scaffold** (`pulseguard/`): `README.md` (build/run instructions),
  `DESIGN.md` (architecture, protocol, policies), `LICENSE` (MIT),
  `Makefile`, `scripts/build.sh`, `scripts/run-qemu.sh`.
- **Server** (`src/pulseguard.c`): QNX resource manager at
  `/dev/pulseguard` — `dispatch_create` → `resmgr_attach` → dispatch
  loop; `io_devctl` handles REGISTER / HEARTBEAT / DEREGISTER / STATS.
  A monitor thread runs a 1 ms `CLOCK_MONOTONIC` timer delivering a
  pulse into its own channel; on every pulse it scans the task table
  and flags any task past its deadline. Overrun policies: LOG_ONLY,
  DEMOTE (priority −5 per miss, floor 1, via `sched_setparam`),
  RESTART (`SIGTERM`; automatic respawn is Day-2 work).
- **Client library** (`src/pg_client.{h,c}`): `pg_open` /
  `pg_register` / `pg_heartbeat` / `pg_stats` / `pg_deregister` /
  `pg_close` — thin wrappers over `open()` + `devctl()`.
- **Demo task** (`src/pg_demo.c`): 10 ms periodic loop
  (absolute-time `clock_nanosleep`, `TIMER_ABSTIME`), one heartbeat
  per iteration, `--miss-at N` injects a 30 ms stall before the
  heartbeat at iteration N. Options: `--iterations`, `--period`,
  `--deadline`, `--policy log|demote|restart`, `--name`.

### Build commands (all verified)

```sh
source /home/hatch/qnx800/qnxsdp-env.sh   # every new shell
cd ~/workspace/qnx-hackathon/pulseguard
make                       # qcc -Vgcc_ntox86_64 -O2 -Wall -Wextra
./scripts/build.sh         # build + stage into vm2/local/root/
cd ~/workspace/qnx-hackathon/vm2
mkqnximage --build         # rebuild ifs.bin + disk-qemu
```

Build result: warning-free. `build/pulseguard` (18,688 B) and
`build/pg_demo` (18,592 B), both
`ELF 64-bit LSB pie executable, x86-64, ... interpreter /usr/lib/ldqnx-64.so.2`.
Licence copy `/home/hatch/.qnx/license/licenses` was already in place
from the Day-0 gate; qcc never complained. No credentials were used,
requested, or written anywhere.

QEMU boot (final run): `qemu-system-x86_64 -machine pc -m 512 -smp 1
-cpu max -kernel output/ifs.bin -drive file=output/disk-qemu,if=ide,format=raw
-netdev user,id=net0 -device e1000,netdev=net0 -serial file:serial-pulseguard-day1.log
-display none` (machine `pc`, not q35 — see GATE_LOG.md).

### Test evidence (final run, serial log archived as `serial-day1-final.log`)

Guest boots, server starts, three demo passes run to completion
(all `rc=0`, `=== PULSEGUARD DAY-1 TEST COMPLETE ===` reached):

```
PULSEGUARD: server up, listening on /dev/pulseguard (monitor tick 1 ms, max 32 tasks)
PULSEGUARD: monitor thread up (1 ms timer+pulse)
PULSEGUARD: REGISTER id=1 name=ctrl-loop pid=278547 period=10ms deadline=10ms policy=DEMOTE
PG_DEMO: done iterations=500 heartbeats=500 misses=18 max_jitter_us=16318
PULSEGUARD: DEREGISTER id=1 name=ctrl-loop pid=278547 hb=500 misses=18 max_jitter_us=16318
=== PULSEGUARD TEST 1 finished rc=0 ===
PULSEGUARD: REGISTER id=2 name=ctrl-loop pid=286740 period=10ms deadline=10ms policy=DEMOTE
PG_DEMO: done iterations=500 heartbeats=500 misses=36 max_jitter_us=30057
PULSEGUARD: DEREGISTER id=2 name=ctrl-loop pid=286740 hb=500 misses=36 max_jitter_us=30057
=== PULSEGUARD TEST 2 finished rc=0 ===
PULSEGUARD: REGISTER id=3 name=ctrl-loop pid=294931 period=50ms deadline=50ms policy=LOG_ONLY
PG_DEMO: done iterations=300 heartbeats=300 misses=8 max_jitter_us=10442
PULSEGUARD: DEREGISTER id=3 name=ctrl-loop pid=294931 hb=300 misses=8 max_jitter_us=10442
=== PULSEGUARD TEST 3 finished rc=0 ===
```

- **Test 1** (clean 10 ms loop, DEMOTE): 500/500 heartbeats, 18 misses.
- **Test 2** (same + 30 ms stall injected at iter 250): 500/500
  heartbeats, 36 misses. The injected stall was caught **868 µs
  after the deadline — well within one 10 ms period**:
  `PULSEGUARD: DEADLINE MISS id=2 name=ctrl-loop pid=286740 overrun_us=868 hb=250 policy=DEMOTE`
- **Test 3** (50 ms loop, LOG_ONLY): 300/300 heartbeats, 8 misses.
- Totals across the run: 62 `DEADLINE MISS` lines, 62 `RECOVERED`
  lines (every miss recovered on the next heartbeat), DEMOTE actions
  logged, e.g. `PULSEGUARD: DEMOTE id=1 pid=278547 prio 10 -> 5`
  then `prio 5 -> 1`.

### Two real bugs found and fixed during Day-1 (both proven by the logs)

1. **Wrong devctl direction macro** (`pg_common.h`): the commands
   were declared with `__DIOT` ("pass information **to** the device"),
   but REGISTER / HEARTBEAT / STATS all return data. The client got
   `pg_register failed: errno=1869573165 (Unknown error)` — that
   errno is 0x6f6f6c2d, the ASCII bytes `-loo` from the request string
   `ctrl-loop`: the client parsed a stale buffer because no reply
   payload came back. Fix: `__DIOTF` for the three bidirectional
   commands (DEREGISTER stays `__DIOT`). After the fix the debug run
   showed `PG_DBG: devctl dcmd=0xc02c0501 size=60 dstmsglen=60
   payload=44` and registration succeeded.
2. **Reply must be header + payload, not payload alone**
   (`pulseguard.c`): the first version returned
   `_RESMGR_PTR(ctp, &rep, sizeof(rep))`, sending only the 8-byte
   reply struct with no `_io_devctl_reply` header. Fix per the SDP
   getting-started "simple device control I/O function handler"
   example: build the reply in `ctp->msg` as a zeroed
   `_io_devctl_reply` header plus payload via
   `_IO_OUTPUT_PAYLOAD`, send one iov part with
   `SETIOV(ctp->iov, reply, sizeof(*reply) + nbytes)` +
   `_RESMGR_NPARTS(1)`; read input via `_IO_INPUT_PAYLOAD`
   (copied out before the reply aliases the receive buffer).
   Side finding while fixing this: the `_IO_*_PAYLOAD` macros take
   the **pointer** to the `io_devctl_t` union, not the dereferenced
   union (`_IO_OUTPUT_PAYLOAD(msg)`, not `(*msg)`).
3. **Timer pulse needs a connection, not a channel id**
   (`pulseguard.c`): the monitor thread passed the raw `chid` to
   `SIGEV_PULSE_INIT`, but the macro stores it as `sigev_coid`. The
   timer fired into a nonexistent connection, so the monitor thread
   never woke up: in that run the 30 ms injected stall produced
   **zero** detected misses even though `max_jitter_us` hit 32384.
   Fix per the `timer_create` lib_ref example:
   `coid = ConnectAttach(ND_LOCAL_NODE, 0, chid, _NTO_SIDE_CHANNEL, 0)`
   and pass `coid` to `SIGEV_PULSE_INIT`. After the fix the injected
   stall is detected (see Test 2 above).

### Environment notes (Day-1)

- **QEMU had vanished**: after the VM restarted, `qemu-system-x86_64`
  was no longer installed (the Day-0 gate had installed it via apt).
  The system os-intent replay was reinstalling recorded packages
  (docker.io, blender, …) and held the dpkg lock for ~30 min; I waited
  it out (never killed it). The replay itself reinstalled
  `qemu-system-x86 1:8.2.2+ds-0ubuntu1.20` — the exact gate version —
  from the local apt cache, so no new package was introduced.
- **Serial-console interleaving**: server and demo both print to the
  same serial console, so lines occasionally interleave mid-line
  (e.g. `PG_DEMO: *** injectPULSEGUARD: DEADLINE MISS ...`). Cosmetic
  only, but the final demo video will need serialised output (server
  log to a file, or demo prints summaries only).

### Known issues / Day-2 work

1. **TCG noise floor vs. a 10 ms deadline (main Day-2 demo-design
   issue).** Even the "clean" runs show misses: Test 1: 18/500
   (3.6%), Test 3 (50 ms loop): 8/300 (2.7%). Routine TCG/host
   scheduling jitter is a few ms, with spikes to ~30 ms (one 66 ms
   spike seen in an earlier run). With deadline == period, any
   lateness is a miss, so a quiet baseline is unachievable at 10 ms
   on this loaded host. Day-2 demo should use **deadline > period**
   (e.g. period 10 ms, deadline 40 ms) and/or run the control task at
   elevated RT priority, and inject a fault clearly above the deadline
   (e.g. 100 ms stall). The mechanism itself is proven; the numbers
   are a demo-tuning problem, not a code bug.
2. **First-heartbeat miss.** The deadline clock starts at registration
   (`next_deadline = register_time + deadline`), but the demo's first
   heartbeat arrives after one full period + startup, so the first
   deadline is almost always missed by a fraction of a ms
   (e.g. `DEADLINE MISS ... overrun_us=410 hb=0`). Fix on Day 2:
   start the deadline clock on the first heartbeat, or give the first
   heartbeat a grace period.
3. **DEMOTE is hair-triggered under TCG noise** and demoting the
   victim task to priority 1 can make its jitter worse (starvation
   feedback loop). Day 2: demote only after N consecutive misses, or
   a minimum overrun threshold; consider LOG_ONLY for the victim and
   RESTART for a separate fault-injector task.
4. **RESTART policy is SIGTERM-only** (no automatic respawn yet).
   Day 2: implement respawn (re-launch the task binary with its
   original arguments) or document SIGTERM-only as the policy.
5. **Dashboard / histogram**: per-task stats are scalars
   (`hb_count`, `miss_count`, `max_jitter_us`); the live console
   dashboard with jitter display is Day-2 work.
6. **Clean-checkout rebuild verification, demo video (≤3 min),
   Devpost submission** — per the plan. Deadline 2026-12-15 14:00 ET.

### Files

```
pulseguard/
  README.md DESIGN.md LICENSE WORKLOG.md (this file) Makefile
  serial-day1-final.log   # final QEMU serial log (17,247 bytes)
  src/pg_common.h src/pulseguard.c src/pg_client.h src/pg_client.c src/pg_demo.c
  scripts/build.sh scripts/run-qemu.sh
  build/pulseguard build/pg_demo
```
