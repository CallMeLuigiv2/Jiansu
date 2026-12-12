# E15c-diag working notes (raw, in order; the notebook entry is written from these)

Started 2026-12-11 evening. Owner away ~2 h, PC idle, background programs closed. Probe bench/e15c_diag.cpp.

## Run a-1 (probe e15c-diag-1, Part A only)

Round trips (mailbox: stream wait + stream write, 64 queued) for 2 s pinned to one LP, with
the Windows per-processor counters over the same window.

| window | trips/s | median us | LP0 interrupts/s | LP0 % interrupt time | LP0 DPCs/s |
|---|---|---|---|---|---|
| idle (start) | - | - | ~1,500 (all LPs 9,932) | 0.8 | 526 |
| rtt on LP 0 | 38,949 | 23.5 | 40,352 | 57.0 | 40,659 |
| rtt on LP 1 | 160,249 | 4.1 | 41,399 | 64.8 | 5,710 |
| rtt on LP 2 | 133,933 | 5.7 | 45,033 | 85.2 | 4,838 |
| rtt on LP 4 | 129,688 | 5.9 | 43,329 | 75.0 | 4,700 |
| rtt on LP 13 | 128,672 | 5.9 | 43,566 | 81.3 | 4,681 |
| rtt on LP 0 again | 33,750 | 26.6 | 35,068 | 64.8 | 35,324 |
| rtt on LP 3 | 128,427 | 5.9 | 43,949 | 78.8 | 4,828 |
| idle (end) | - | - | 1,696 | 2.3 | 562 |

Facts:
- Whenever the GPU is doing round trips, LP 0 takes ~35,000-45,000 interrupts/s and spends
  57-85% of its time in interrupt handlers. Other LPs: under 3,100 interrupts/s each.
- The interrupt rate does NOT follow the trip rate (41k/s with 160k trips/s on LP 1).
- On LP 0, trips/s ~= interrupts/s (38,949 vs 40,352; 33,750 vs 35,068) and DPCs/s ~= trips/s.
- Interrupt time per interrupt: 0.57/40k = 14 us (rtt on LP 0) to 0.85/45k = 19 us (rtt on LP 2).

Working explanation (to test): the GPU raises ~40k interrupts/s while it is doing this work, all
handled on LP 0, each taking ~14-19 us. A thread on LP 0 only runs between handlers, so each
of its trips waits out one handler: 4-6 us + ~19 us = the 23-27 us measured. LP 1 (same core)
is not slowed (4.1 us): the handler takes LP 0's time, not the core's.

Open: what makes the interrupts? Candidates: the pending stream wait (GPU polls host memory /
yields), the stream write values, any GPU work (kernel completion), copies. Part A2
(e15c-diag-2, built as build/e15c_diag2.exe) runs each kind of work alone, 1.6 s each, with the
counters and the GPU clock.

Also open: why 5.7-5.9 us from LP 2/4/13/3 but 4.1 from LP 1. E15c saw 4.0 warm everywhere but
LP 0; here only LP 1 hit 4.1. The GPU clock was not recorded in a-1 (added in diag-2).

## Runs c-1, b-1 (diag-1), a2-1/a2-2 (diag-2/3), c-2, b-2 (diag-4), smoke-5, b-3 (diag-5), b-4 (diag-6)

### Unknown 1: the occasional slow token. CAUSE FOUND, FIX SHOWN.
- Mechanism: one of our threads pinned to one LP (a worker, the main thread, or the thread running
  the CPU layer) is taken off its LP by another ready thread. A pinned thread cannot move to an idle
  LP, so it waits for the intruder: up to a whole time slice (seen 5-32 ms; 58-67 ms under heavy load).
- Detectors (diag-4/5): worker "gap before start" (time since its last spin iteration), the
  dispatcher's largest wait-loop gap, and every thread's off-CPU time = wall - own CPU time
  (QueryThreadCycleTime, 3,697.7 cycles/us = the 3.7 GHz TSC). GPU stamps: layer done, copy to host
  done, GPU resumed. Every slow token gets a named cause or "unexplained".
- host_func (b-1, b-2, b-3): the driver's callback thread (unpinned) sometimes starts on a worker's
  LP (mostly LP 8; 6 of 10,500 layers quiet), pushes the worker off, then spins waiting for that very
  worker until its time slice ends. Proof per slow token: late worker LP == callback LP; late
  worker's gap before start == the skew (12,056 vs 12,051 us etc.); the callback's own wait-loop gap
  stays 10-13 us (it never stopped running).
- Carry-over from host_func to the next cells (my idea from E15c's order): REJECTED (b-2: mailbox
  after host_func, 0 slow of 1,000).
- Core parking: REJECTED (CPMINCORES AC = 100%, all LPs "Parking Status" 0).
- Callback's ideal processor = LP 8?: REJECTED (ideal = LP 11 in 8,400 of 8,400 layers). Why it
  lands on LP 8 is still open; needs a Windows scheduler trace (admin).
- Background-load tests (b-3 light: threads wake every 1 ms, run 100 us; b-4 heavy: run 30 ms, sleep
  30 ms), 400 tokens per cell:

| variant | load | mailbox_graph | mailbox | host_func | driver_sync |
|---|---|---|---|---|---|
| base | none | 0 | - | 6 | 1 |
| base | 8 light | 0 | - | 50 | 0 |
| base | 24 light | 1 | - | 94 | 3 |
| base | 6 heavy | 2 | 4 | 18 | 5 |
| base | 12 heavy | 21 (max 58 ms) | 24 | 129 | 16 (max 67 ms) |
| high priority | none / 8 / 24 light | 0/0/0 | - | 0/0/0 | 0/0/0 |
| high priority | 6 / 12 heavy | 0 / 0 | 0 / 0 | 0 / 3 | 0 / 0 |
| six workers | none / 8 / 24 light | 0/0/1 | - | 1/11/98 | 0/0/0 |

  High priority = main thread and workers at THREAD_PRIORITY_HIGHEST. The 3 left in host_func at 12
  heavy are "up_late"/"signal_late": the driver's callback thread is not ours to raise.
  Leaving LPs free (six workers) helps only on a quiet PC.
- E15c's slow mailbox cells (run 1 orders 8-9, p90 ~2x median, worst 30-44 ms) fit "background
  CPU-bound work took our LPs": heavy load reproduces the same shape and causes. Which program it was
  in E15c cannot be recovered: E15c sampled background CPU only at start and end.
- driver_sync: one quiet slow token (b-3) = main thread off the CPU 32.5 ms inside cuStreamSynchronize.

### Unknown 2: LP 0 is slow. CAUSE FOUND (correlational + mechanism; intervention needs admin).
- a2-2: what makes GPU interrupts (all on LP 0, ~13-16 us of handler time each):
  CPU polling cuStreamQuery 11 M/s: 1,083/s (idle level). One stream wait held 0.3 s: idle level.
  Big kernels, GPU 100% busy: 2,656/s. One write value per submission: 34,844/s (~1 per op).
  One copy per op: 28,306/s. Round trip every 20 us: 40,916/s. Ceiling ~53,000/s, LP 0 76% in handlers.
- So each small GPU operation that completes raises about one interrupt, handled on LP 0. A thread on
  LP 0 waiting for that very completion sees it only after the handler: 5.9 + ~15-19 = the 23-27 us.

### Unknown 3: copy-engine cost. CAUSE FOUND.
- c-2: same engine back to back is cheap: d2h->d2h 4.9 us/op, h2d->h2d 3.3, kernel->kernel 3.1.
  Any change of engine costs 36-42 us/op (d2h->h2d too: two copy engines), with ~1 interrupt and
  ~2 DPCs on LP 0 per change. Fits WDDM 2.x (HAGS off) resolving cross-engine dependencies on the CPU
  (research note docs/research/R-diag-windows-gpu-interrupts.md, Microsoft monitored-fence docs).

### Unknown 4: host_func slower than driver_sync. CAUSE MEASURED.
- Phase medians per layer (b-3, zero copy, quiet): signal (copy to host done -> CPU code runs):
  host_func 28.8-33 us vs driver_sync ~0 (spinning) vs mailbox ~0. up (CPU done -> GPU resumed):
  host_func 27-33, driver_sync 35-37, mailbox_graph 11-13. host_func pays a thread wake-up (~30 us)
  per layer: 21 x ~25-30 us ~= the 0.34-1.2 ms per token E15c measured.

## Later runs: d-1 (diag-7), e-1 (diag-8), f-1 (diag-9), b-5 + g2-* (diag-10)

### d-1: dose-response for LP 0 FAILED as a design (lesson)
- The round trips being measured already push LP 0 to ~41-51k interrupts/s (its ceiling); the
  extra load could not raise it. The load thread itself only reached 4.4-6.4k ops/s, which led to F.

### Sub-anomaly: round trip 4.0 vs 5.8 us (E15c "warm" vs "from idle"). CAUSE FOUND: GPU power state.
- e-1, 100 ms slices: P2 (mem 10,251 MHz, PCIe gen 4): 4.0-4.1 us, at SM 2,805 or 2,490 MHz alike.
  After ~3 s of nothing but round trips the driver drops to P5 (mem 810, gen 2): 5.6-5.9 us.
  From idle P8 (mem 405, gen 1): 8.7 us, then 5.9 us. The SM clock alone does not matter.

### New finding F: in one CUDA context all streams act as one queue (WDDM, HAGS off).
- f-1 (2nd stream's tiny op latency while stream 1 ...):
  alone 29-34 us. stream 1 holds a wait (200 ms at a time): BLOCKED, mean 122-205 ms (write op or
  tiny kernel, normal or highest stream priority alike). stream 1 big kernels: lockstep (180-195 us).
  A SECOND CONTEXT is not blocked outright: mean 29 ms per op during the held wait (Windows switches
  contexts after ~29 ms), 270 us during big kernels.
- Meaning for Tonghe: while the GPU waits on a mailbox, nothing else in the context runs. Overlap
  must come from GPU work queued BEFORE the wait in the same queue; a second stream does not help.

### New finding G: mailbox waits delay other programs' GPU work (compositor-like test)
- First attempt (b-5, g-*) was WRONG: my frame timer polled with sleep_for(200 us), which on Windows
  sleeps a whole 15.6 ms tick; the control (our context idle) showed the same 15.7 ms. Fixed (spin +
  high-resolution timer) and rerun (g2-*). Old g-* files deleted.
- g2-*: a second context runs a frame every 16.7 ms (one 64 MiB read ~0.2 ms, or eight ~1.2 ms):
  our side idle 0.21 / 1.24 ms; continuous big kernels 0.32 / 1.34; driver_sync tokens 0.31 / 1.34;
  mailbox_graph tokens 4.4 / 5.5 ms mean, max 8.9 / 10.0 ms. Our tokens: 0 slow; median +0.1-1 ms.
- Reading: the other context gets the GPU when our queue empties (between tokens in mailbox mode:
  mean ~ half a token 8.75/2, max ~ one token) or after a ~29 ms time slice (f-1).
  Prediction (untested): real-model tokens longer than ~30 ms -> other programs wait up to ~30 ms.

### h-1 (bench/lp0_poll.cpp, probe lp0-poll-1): the LP 0 INTERVENTION. Unknown 2 now shown causally.
- Same round trip without the GPU queue: poll_kernel (1 thread) polls host memory and answers in
  host memory; no queue operation completes per trip. GPU at P2 / gen 4 throughout.
  kernel polling: LP 0 1.40 us = LP 1, 2, 4 1.40 us; LP 0 interrupts 353-1,802/s (idle level), ~0-2.6%.
  queue trip:     LP 0 22.5-22.8 us vs LP 1, 2, 4 4.0 us; LP 0 41-54k interrupts/s, 52-74% in handlers.
- So: remove the per-operation interrupts and LP 0 behaves like every other LP.
- Bonus: kernel polling is 1.40 us per trip vs 4.0 (queue), and puts no interrupt load on LP 0.
  Revises my earlier "persistent polling kernel ~0.05 ms, not worth it": the per-trip saving is
  still ~2.6 us x 21 = ~0.05 ms per token, but it also removes the LP 0 interrupt load (most of a
  core) and may avoid the queue blocking of finding F. Open design question (not run yet): does a
  running poll kernel block other streams / other contexts the way a pending stream wait does?
- Reproduced repeat b-6 (diag-10): base + 12 heavy: mg 22, mb 22, ds 16 slow of 400; high priority 0/0/0.
- Residual "cpu_layer_slow_while_running" tokens: late start 5-49 ms but the late worker's gap
  0.1-0.3 us. Detector hole: the worker takes `last` AFTER reading gen, and the dispatcher stamps
  `dispatched` BEFORE posting gen. A preemption inside either window is not seen. Fix after review:
  timestamp before the read; stamp both before and after the post.

### h-2 (lp0-poll-2): does a running poll kernel block other work? YES, harder than a stream wait.
- Other work while stream 1 does round trips for 1.2 s (tiny kernel on a 2nd stream of the same
  context, from LP 6; a 0.2 ms "frame" every 16.7 ms in a 2nd context, from LP 8):
  none:        stream-2 kernel mean 27-34 us (max 215); frame mean 0.22 ms, 72 frames
  queue trips (batches of 64, queue empties every ~0.4 ms): stream 2 mean 137 us (max 0.8 ms);
               frame mean 0.34 ms, 73 frames
  poll kernel (runs of 0.3 s): stream 2 max 300 ms (= a whole poll run), mean 565 us, 2,237 ops
               (vs ~40,000); frame mean 29.6 ms, max 40 ms, only 21 frames in 1.2 s
- So even a one-block kernel on one stream blocks a tiny kernel on another stream of the same
  context: separately submitted work from different streams does not run side by side here.
  Inference (untested): with HAGS off, Windows sends one batch at a time per context per engine.
  Test: HAGS on (owner's call, needs a restart); device attribute "concurrent kernels".
- For Tonghe: a persistent polling kernel gives the fastest trip (1.4 us) and no interrupts, but
  while it runs other programs get the GPU only every ~30 ms (visible stutter) and nothing else in
  the context runs. It would have to BE the layer loop (one kernel doing all the GPU work), or run
  in short bursts.

### i-1 (bench/concur_check.cpp): WHY streams serialize. Finding F refined.
- Driver attributes: concurrent_kernels 1, async_engine_count 5, tcc_driver 0, kernel_exec_timeout 1.
- A ~50 ms one-block kernel on stream 1 and a tiny kernel on stream 2, 3 repeats each:
  A, tiny handed to the GPU 5 ms after the long one: tiny done 45,093-45,412 us after launch (waited).
  B, both queued, then handed over back to back: tiny done 57-89 us after launch (side by side).
- So the GPU runs work side by side only within one hand-off. A later hand-off waits until everything
  handed over earlier is finished (a pending stream wait included). Fits WDDM 2.x with HAGS off sending
  one batch at a time per context (inference; HAGS-on test is the owner's call).
- For Tonghe: GPU work that must overlap has to go in the same submission (e.g. one CUDA graph with
  parallel branches). A second stream submitted later does not overlap.

### h-3 (lp0-poll-3 --idle-trace): E15c's "LP 0 faster from idle (18 us) than warm (23 us)". MOSTLY EXPLAINED.
- 200 ms slices. LP 0: 1.04-1.06 interrupts and ~1 DPC per trip in EVERY state (LP 2: 0.31-0.44 per
  trip: interrupts are shared between trips when the waiting thread is not on LP 0).
- LP 0 from idle: the GPU went straight to P2 but at SM 2,490 MHz: 17.9-18.0 us; after ~1.4 s P5 (SM 975,
  mem 810, gen 2): 23.3-23.7 us. LP 0 warm (P2, SM 2,805): 22.5-22.6 us.
- LP 2 from idle: P8 8.6-8.7 us, then P5 5.9; warm P2 4.0 (2,490 or 2,805 alike: e-1).
- So LP 0's extra per trip (its trip minus LP 2's in the same state) is ~13.9 us at P2/2,490,
  ~18.5 us at P2/2,805, ~17.4 us at P5. E15c's "faster from idle on LP 0" = the GPU at the lower boost
  clock, where the per-trip interrupt + DPC is cheaper. Every other LP: faster warm because P2 > P5 > P8.
- STILL OPEN: why the handler takes longer at the higher boost clock. "% Interrupt Time" per slice is
  too coarse (sampled at the 64 Hz tick: steps of 7.8%). Settling test: a kernel trace of interrupt
  and DPC durations (xperf -on PROC_THREAD+LOADER+INTERRUPT+DPC), needs admin -> the owner's call.

### j-1, j-2 (bench/enqueue_cost.cpp): E15c's "queuing a copy-engine token costs 0.7-1.4 ms". EXPLAINED.
- One kind of call, 100 in a row: tiny kernel 1.33-1.39 us, copy kernel 1.35-1.41, 8 KiB memcpy 0.88-0.91,
  write value 0.55. Cheap: per-call cost cannot make 0.7 ms (a token is ~126 calls).
- Mixed, per layer (21 layers per batch): zero-copy mailbox layer 5.2 us (110 us per token; E15c 118-287);
  copy-engine mailbox layer 36.0 us (756 us per token; E15c 0.7-1.4 ms); kernel-d2h-h2d 34.1 (3 engine
  switches); kernel-d2h 16.0 (2); d2h-d2h-kernel 17.2 (2); kernel-copykernel-copykernel 4.2 (0).
- So each engine switch in the queue costs the CPU ~7-10 us to queue (inference: the driver closes one
  batch per engine and starts another), on top of the GPU-side 36-42 us per switch (c-2).
- Also explains E15c "the mailbox is even slower than the driver wait with copy engines": the queued
  token pays every switch on both sides; driver_sync's CPU waits break the chain. (The direct test,
  a chain with a CPU wait between d2h and h2d, is not run yet.)

### Code review of e15c-diag-10 (docs/reviews/E15c-diag-code-review.md, fresh Sonnet): 4 WRONG, 14 MISLEADING
Fixed in e15c-diag-11 (and lp0-poll-4, concur-check-2): W1 pool deadline 2 s -> 300 ms; W2 clock offset
measured before AND after each cell, used as a line, drift reported; W3 GPU noise waits for its first frame
before any cell, fails at once; W4 host_func signal/down -> "callback_thread_late", driver_sync start ->
"launch_or_gpu_start"; detector hole: worker takes its time BEFORE reading the job counter, dispatcher stamps
before and after posting ("dispatcher_paused_while_posting"); M1 NVML every 25th token (--nvml-every), its
cost reported; M2 no heap in cpu_layer, ideal processor read only for host_func; M3 cycle-rate min/max;
M4 worst_share, "spread_over_layers" below 0.5; M7 GPU noise on LP 23 not LP 1; M8 big kernels: main waits
on host memory not in the driver, Load timed from before submit like Load2, GPU-clock test below; M9 clock
per Part F condition; M13 trips/s counts every trip; M14 --only-e = clock trace, --only-f = F1 + F2;
m1 cal slot cleared; m2 pins checked; m3 _Exit; m6 light noise needs the high-res timer; m7 stamps_missing;
m8 store_lag; m9 reserve; m10 summary script. Not changed (said in the write-up instead): M5 quote
signal+up together, M6 driver_sync "up" includes the next launches, M10 dose test shares the context,
M11 events make switches (both numbers quoted), M12 phase percentiles are over layers x tokens; m4/m5 leaks.

### i-2 (concur-check-2): finding F on the GPU's clock (review M8 b, c). CONFIRMED, and sharper.
- Stream 1: stamp S1 -> X -> stamp S3 -> flag; stream 2: one stamp S2. The CPU waits only on host memory.
  3 reps each, every rep the same verdict:
  | stream 2 | X = 100 ms hold, S2 handed over at +5 ms | X = 50 ms kernel, S2 at +5 ms | queued together |
  | same context | S2 at 100.07-100.08 ms (after S3) | 50.02 (after S3) | -0.01 ms (at once) |
  | same context, highest priority | 100.07-100.08 | 50.02 | -0.01 |
  | second context | 25.7-26.7 ms | 25.8-33.3 ms | -0.06 |
- So in one context a later hand-off runs only after EVERYTHING handed over before it is done (S2 lands
  10-20 us after S3), whatever its stream's priority, and the hold was proven to be on the GPU (S1 seen
  first). No driver lock involved (no thread spun in the driver). A second context gets the GPU after
  ~21-28 ms (from hand-over): a time slice. HAGS off (hwschmode 1).

### Fix check of e15c-diag-11 (docs/reviews/E15c-diag-fix-check.md, a second fresh Sonnet): 2 WRONG
- X1 (safety): release_all() pre-satisfies `done`, and poll_kernel checked `stop` and its time limits only
  while waiting, so on Ctrl-C/die during a poll run it would keep answering for ~2^31 trips (past the 2 s
  GPU timeout). Fixed in kernels.cu: stop and the 400 ms limit are checked before every trip (PTX checked:
  the loop reads stop after each trip, then the 400 ms test).
- X2 (my test design): concur-check-2's "kernel_together" flushed S2 ALONE, before stream 1 was even
  launched, so its "-0.01 ms, at once" column tested nothing. concur-check-3: both queued, then flushed back
  to back; plus "kernel_s1_flush_only" (does flushing stream 1 hand over stream 2's queued work too?).
  The hold and kernel_later columns of i-2 stand (they were right).
- Also fixed (e15c-diag-12, lp0-poll-5): Y1 the spread rule uses the worst LAYER's share (one event can
  span two phases of a layer); n3 no "spread" without a worst phase; n1 GPU noise checked after every cell;
  n2 light-noise timer checked at start; n5 guard on the fixed arrays; n8 tokens right after an NVML read
  are marked (`after_nvml`); n9 GPU-only phases from integer ns; m9 clock_trace reserve; n6/n7 lp0_poll
  pins checked and _Exit.
- Left, said in the write-up: Y2 sm_mhz per token is the last reading (up to 24 tokens old; field renamed
  sm_mhz_last in tok lines); Y3 the GPU-noise thread on LP 23 shares a core with the worker on LP 22
  (every core runs one of our threads; g2 had it on LP 1: compare); Y4 Part D latencies are timed from a
  different point since v11 (Part D not rerun); most of M2 (cycle-time calls inside spans; no stamps-off
  cell: instead, the instrumented token is compared with E15c's uninstrumented one); M3's baseline
  subtraction (slow tokens are >= ~4 ms over the median, the 1-3 us baseline cannot change a cause).
- Lesson (mine): version-string bumps done with unchecked replace() silently missed twice (lp0_poll stayed
  "lp0-poll-1", enqueue_cost "enqueue-cost-1"); and I edited lp0_poll without rebuilding it. Now every bump
  is asserted, and the final batch rebuilds everything first.
- Everything is rerun with the checked code as one dataset (final-*). The first final batch (e15c-diag-11,
  20:27-20:3x) is superseded and deleted by the rerun.

### First final batch preview (e15c-diag-11, superseded) and two additions for e15c-diag-12
- High priority did NOT starve the background threads: noise wakes/s base vs high priority 5,143 vs 5,100
  (8 light), 15,634 vs 15,637 (24 light), 96 vs 96 (6 heavy), 191 vs 191 (12 heavy). But no load here
  needed more than the ~13 LPs we leave free, so the cost to other programs under heavier load is NOT
  measured.
- host_func intruder pattern: in that run the callback thread's ideal LP was 15 and 769 of 773 late starts
  (24 light) were on LP 14 = the SMT sibling of LP 15, a worker LP. Earlier runs: ideal 11 -> late LP 8;
  ideal 10 -> late LPs 8 and 10. The ideal LP is set per process run (not by us).
- Addition 1, INTERVENTION confine_callback: from inside the callback, its thread's affinity is set (once)
  to LPs none of our threads use (mask 0xaaaaa8: LPs 3,5,...,23). Smoke (smoke-12, 300 tokens):
  quiet 0 slow; 24 light 2 slow (both "worker_off_cpu_before_its_job" on LPs 4/20 = the noise threads,
  not the callback; no late start on a callback LP). Unconfined base, same load: 65 of 400 (batch 1).
- The callback thread's base priority is 0 = THREAD_PRIORITY_NORMAL, the same as our workers. So it does
  not win by base priority. Hypothesis: Windows' wake-up boost (a thread whose wait is satisfied gets a
  temporary dynamic boost). Research note requested (R-diag-windows-scheduling.md).
- Addition 2, detector: driver_sync "up_late" tokens with no evidence (e.g. +5.0 ms): in driver_sync the
  up phase includes the main thread's launch calls, which were not covered by any off-CPU measurement.
  New: launch_off (main thread off the CPU from a layer's CPU end to its next sync), cause
  "main_thread_off_cpu_while_launching".

### Fix check 2 (docs/reviews/E15c-diag-fix-check-2.md, a third fresh Sonnet): WRONG 0, MISLEADING 7
- X1, X2 confirmed fixed; no new safety hole. Misleading items go to the write-up: driver_sync launch pauses
  can still land in `gpu` (labelled gpu_side; check the final data for any); launch_off spans 3 launch calls;
  the confine LPs are the workers' SMT siblings (no preemption, but shared cores) and noise threads can run
  there; concur "s1_flush_only" = 0 cannot tell "not handed over" from "queued behind X" (only a 1 is
  informative); who_wakes "kernels_64_batched_events" counts 65 ops per batch but queues 129 (64 kernels +
  64 events + 1 write): read it per submission; enqueue_cost cannot separate "engine switch" from "the
  driver submits at a switch", and the per-switch figure is ~7 us with 2 switches, ~10 with 3.
- Tables script: copy-engine cells showed 0 for down/up_gpu (not printed): fixed (printing only).

### Batch 2 (checked code, e15c-diag-12): host_func slow tokens depend on the callback's IDEAL LP
- The driver's callback thread gets a different ideal LP in every process run (Windows assigns it):
  batch 1 noise run: ideal 15 -> 769 of 773 late starts on LP 14 (worker, sibling of 15); 37/65/28/145 slow
  (8 light / 24 light / 6 heavy / 12 heavy). Batch 2 quiet run: ideal 22 -> 19 of 21 late starts on LP 20;
  15 slow of 500 quiet. Batch 2 noise run: ideal 3 (sibling of the main thread's LP 2, no worker) -> 0 late
  starts on the callback's LP; 0/3/4/21 slow, the rest being noise threads preempting workers.
  Earlier: ideal 11 -> LP 8; ideal 10 -> LPs 8, 10; smoke-12 ideal 13.
- So E15c's run-to-run spread of host_func is explained by a per-run placement we do not choose. Which
  LP exactly the callback takes, given its ideal LP, is not a simple rule (sibling 14 for 15; 20 for 22;
  8 for 11) -> the scheduler trace (admin) would show it.
- confine_callback (batch 2): ideal 3 again, so base was already low: 0/0/4/6/22 slow (quiet/8/24/6h/12h),
  none on a callback LP. Shows confinement is safe, not that it helps (no contrast in this run).
- CAUSE TEST added (e15c-diag-13, only new variants): set the callback's ideal LP ourselves, from inside
  the callback: 14 (a worker's LP), 15 (a worker's sibling), 3 (the main thread's sibling). Prediction if
  the ideal LP decides where it intrudes: many late starts on/near LP 14 for 14 and 15, few for 3.

### Batch 2 checked (final-*, e15c-diag-12) + cause tests (e15c-diag-13, who-wakes-2, concur-check-4)
- CAUSE TEST, host_func slow tokens (final-b-callback_ideal_*.jsonl, 400 tokens, quiet / 24 light / 12 heavy):
  ideal 14 (a worker's LP): late>1ms on LP 14 = 11 / 976 / 490; slow 7 / 77 / 155; median 10.2 / 26.3 / 18.0 ms
  ideal 15 (its SMT sibling): late on LP 14 = 6 / 1,190 / 240;     slow 6 / 82 / 114; median  9.8 / 28.0 / 13.5 ms
  ideal 3 (main thread's sibling, no worker): 0 / 0 / 0 on callback LPs; slow 0 / 3 / 32; median 9.9 / 10.2 / 10.1 ms
  => the callback thread's ideal LP decides which worker it pushes off. Placement as seen in all runs:
  ideal 14 -> 14, 15 -> 14, 11 -> 8 (and 10), 10 -> 8/10, 22 -> 20, 3 -> none, 13 -> none. Exact rule: not
  documented ("a hint"); the scheduler trace would show it.
- NVML (batch 2, ideal 11 in those processes): host_func slow every-1 146/181, every-25 160/137, never 181/124;
  mailbox_graph 29/35, 30/41, 28/21. NVML reads are not a cause.
- who-wakes-1's per-thread rows were WRONG (my bug, not caught by fix check 2): PDH thread instance names
  ("svchost#k/index") are renumbered during a window, so PDH subtracted different threads' counts (1,426%
  CPU for one thread). who-wakes-2 reads the system process list (NtQuerySystemInformation) before and after,
  keyed by pid/tid/creation time. Interrupt/DPC columns were not affected.
- who-wakes-2 (3 runs): ONE System-process thread, priority 16 (base 16), wakes once per hand-over to the GPU:
  1.00-1.03 context switches per submission with one op per submission (write_each: 28,668/s at 28,638 ops/s),
  2.5-3.8 per batch of 64 kernels, and 0.98 per OP when copies alternate D2H/H2D (63.7 per batch): every
  engine switch goes through this CPU thread. CPU 9-10 us per wake. Our own CUDA driver threads: ~0-9 cs/s.
  Consistent with Windows' GPU scheduler (HAGS off: the OS schedules GPU work from the CPU); the module
  can't be named without symbols / the admin trace.
- Second interrupt stream: in per-op work, LP0 + the busiest other LP ~= GPU interrupts (~ops) + that
  thread's wakes: e.g. 31,737 + 27,911 = 59.6k vs 61.6k; 56,898 + 1,801 = 58.7k vs 57.3k (thread on LP 0 that
  window). The extra stream moves between runs (LP 0, 1, 2) as the thread's LP does. Sums within ~0-20%.
  Interpretation: wake-up interrupts (IPIs) for that thread. Direct proof (IPI events, thread's LP) = admin trace.
- concur-check-4: device says concurrent_kernels=1, async engines 5, WDDM. Yet same context: 36/36 rows
  waited for stream 1, INCLUDING spin_kernel (one thread spinning on the GPU clock, no memory touched), and
  with CUDA_MODULE_LOADING=EAGER (final-i-eager: 36/36; lazy loading ruled out, research lead). Second
  context: in after 25.5-40.7 ms, or first (S2 - S1 = -0.1 ms, label fixed to ran_before_stream1_started).
  Research note R-diag-wddm-stream-concurrency.md: NVIDIA forum replies say WDDM makes concurrency hard to
  get; a 2025 thread fixed by TCC; HAGS reports mixed. Test that would decide: HAGS on (owner's call).

### Fix check 3 (docs/reviews/E15c-diag-fix-check-3.md): WRONG 0, MISLEADING 5 (all taken in the write-up)
- System thread: "once per piece of work sent to the GPU" (not "per hand-over"); submit vs completion not shown.
- Second interrupt stream back to "not explained": fits write_each only (0.83-1.04), not the other kinds.
- CPU per wake: 5.7-20.6 us, tick-sampled.
- concur: an observation; tiny S2 work only; HAGS off = the registry value; WDDM vs this driver not separable.
- Ideal-LP test: strong under load (972 of 976 late starts while the callback ran on LP 14); weak quiet
  (13 of 8,400 layers on LP 14); one run per variant; the ideal-3 control differs in two ways.

### Privacy fix (who-wakes-3), found in my pre-commit scan
- who-wakes-2 printed the start module of each of its own threads; one was a DLL that another program on
  the PC injects into processes, which names that program. who-wakes-3 prints a module only if it is the
  probe, the NVIDIA driver's or Windows' own (else "other"). In final-k, final-k-rep2 and final-k-rep3 that
  field was redacted to "other" after the runs (33 values); no number changed.

### Results check (docs/reviews/E15c-diag-results-check.md): WRONG 2, MISLEADING 9 (all taken)
- W1: ideal-3 row put 0 under "late starts on LP 14"; the files say 2 (24 light) and 3 (12 heavy). Fixed.
- W2 (privacy): this file named a background program; replaced.
- NEW TEST from its point "high priority never tried with a misplaced callback" (e15c-diag-14,
  final-b-high_priority_callback_ideal_14/_15.jsonl): with workers at THREAD_PRIORITY_HIGHEST, the callback
  (ideal 14 or 15) ran on LP 14 in 0 of 8,400 layers in every cell; slow 0/0/7 (ideal 14) and 0/0/4
  (ideal 15) for quiet / 24 light / 12 heavy, against 7/77/155 and 6/82/114 at normal priority; median
  10.2/10.5/10.2 ms against 10.2/26.3/18.0. High priority protects the workers from the driver's thread too.

### Note on a2-1.err (found in the pre-commit pass, explained)
- a2-1 (e15c-diag-2) stopped with CUDA_ERROR_INVALID_VALUE: its "no_barrier" conditions called
  StreamWriteValue32 with flag 1 (CU_STREAM_WRITE_VALUE_NO_MEMORY_BARRIER), which this driver rejects.
  diag-3 removed those conditions; a2-2 is the complete run of that part.

### Results check 2 (docs/reviews/E15c-diag-results-check-2.md): WRONG 0, MISLEADING 2, MINOR 5 (all taken)
- Alexandria said "settled" for slow tokens: now "mostly explained" (1,601 of 1,877 with one named cause,
  276 spread over layers), plus: E15c's quiet mailbox slow tokens did not recur (0 of 500, both cells).
- "One run per cell" added where the high-priority results are quoted.
