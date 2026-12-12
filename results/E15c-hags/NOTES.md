# E15c-hags: notes (the same probes with hardware GPU scheduling ON)

## Conditions

- 2026-12-11. The owner turned hardware-accelerated GPU scheduling (HAGS) on in Windows' settings
  (`HwSchMode` 2) and restarted the PC at 22:56. Same driver (610.88), Windows build 26300, Balanced
  power plan. Every jsonl's `system` line carries `"hags_hwschmode":2`.
- Checked before the batch (23:07) and again before the `wait_anatomy` runs (23:44): Task Manager
  not running; Ollama running with no model loaded (`ollama ps` empty; not ours, left alone); the status bar
  stopped for the runs and started again after.
- The batch (`runs.sh`) is E15c-diag's final pass and cause tests, unchanged, with the same file
  names: 23:09:56 to 23:24:56, 33 runs, every `.err` file empty. Probe versions: e15c-diag-14,
  lp0-poll-5, concur-check-4, enqueue-cost-2, who-wakes-3 (E15c-diag's `final-k` used who-wakes-2).
- `wait_anatomy` (new, `bench/wait_anatomy.cpp`), three runs at 23:44 to 23:45 after two smoke runs
  of earlier versions (`wa-smoke.jsonl`, `wa-smoke2.jsonl`: kept as records, no number is taken from
  them) and a code review by a different model.
- HAGS off is E15c-diag (`results/E15c-diag/`), run about 2 to 3 hours earlier on the previous boot
  (versions e15c-diag-12 to -14, which differ in added variants and analysis fixes only).

Tools: `python tools/e15c_diag_tables.py results/E15c-hags` (the same tables as E15c-diag);
`python tools/hags_compare.py` -> `out-compare.txt` (off and on side by side);
`python tools/wait_anatomy_tables.py results/E15c-hags/wait-anatomy-rep*.jsonl` -> `out-wait-anatomy.txt`.

## 1. What got better with HAGS on

| Test | HAGS off (E15c-diag) | HAGS on |
|---|---|---|
| I: a second stream's kernel while stream 1 holds a wait (54 cases) | waited for stream 1 in 36, ran later but before stream 1 finished in 16, ran before stream 1 started in 2 | ran at once in 48, ran later but before stream 1 finished in 6 |
| F: a second stream's op (same context) while stream 1 holds a wait | mean 155,095 to 206,926 us | mean 9.4 to 11.3 us |
| F: the same from a second context | mean 29,689 to 31,121 us | mean 9.1 to 9.2 us |
| F1: one write per submission, alone | mean 34.4 and 38.0 us | mean 9.2 and 9.6 us |
| G: a frame drawn by a second context (1 read) beside our mailbox graph | mean 4,253 us, max 9,306 | mean 342 us, max 519 |
| H: a second stream's tiny kernel while a polling kernel runs | mean 539 us, max 300,044 | mean 11.1 us, max 251 |
| H: another context's frame while a polling kernel runs | mean 29,625 us, max 63,548 | mean 827 us, max 2,007 |
| H: the same frame with no queue work of ours | mean 196 and 197 us | mean 184 and 185 us |
| F: a write from a second context beside stream 1's big kernels | mean 269.4 us | mean 268.7 us (no change) |
| C: copy to host then copy to GPU, per op | 42.3, 42.7 us | 7.8, 7.7 us |
| C: kernel, copy to host, copy to GPU, per layer (no events) | 112 us | 50 us |
| C: a kernel and a copy in turn, per op | 30.1 to 42.4 us | 24.0 to 29.8 us |
| H: stream round trip on LP 0 against LP 2 | 22.5 against 4.0 us | 53.7 to 54.3 against 53.4 to 65.4 us (LP 0 no longer special) |

`concur_check`'s setup line: the driver reports `async_engine_count` 5 with HAGS off and 1 with it on.

## 2. What got worse: a stream memory operation after another operation costs 17 to 26 us

Round trip through the GPU's queue (the GPU waits for a value in pinned memory, then writes a flag):

| Test | HAGS off | HAGS on |
|---|---|---|
| H, LP 2, warm | 4.0 us | 53.4 to 65.4 us |
| E, LP 2 after warm-up (P2) | 4.0 to 4.1 us | 52.2 to 61.7 us |
| E, LP 2 from idle (P8) | 8.7 to 8.8 us | 74.0 to 93.1 us |
| A: one LP at a time (2 s windows) | 5.6 to 5.9 us (LP 0: 23.1 and 26.6) | 60.8 to 80.7 us; in six of the seven windows the SM clock read 210 to 330 MHz: about 12,000 trips per second did not keep the clocks up |

`wait_anatomy` (`out-wait-anatomy.txt`, three runs, GPU warmed, P2):

Ranges are over the three runs (each run's median per step).

- **W3 trains** (8 operations queued in one submission; a watcher thread notes when each one shows in
  host memory, from the first enqueue call):
  - stream writes: the first shows 5.6 us after the first enqueue call starts, the second 18 to 20 us
    after it, each next one 23.9 to 26.3 us after the one before;
  - tiny kernels: each 4.1 to 4.5 us after the one before, which is the time of one launch call: the
    GPU keeps up with the CPU's calls;
  - kernel then write, alternating: a write 16.9 to 23.3 us after the kernel before it; a kernel
    2.5 us after the write before it;
  - satisfied wait then write: 48.3 to 50.3 us per pair (all steps);
  - LP 0 kept busy by a spinning thread (so it never sleeps): writes 24.4 to 26.6 us apart from the
    third on; no gain.
- **W2** (64 queued, none blocks), per operation from the flush: writes 21.1 to 22.1 us; satisfied
  wait then write 43.1 to 43.6 us per pair; 64 satisfied waits then one write 20.6 to 22.0 us per
  wait.
- **W1** (the CPU writes the value D us after it saw the previous answer; six readings per D, two
  passes of three runs): the answer takes 49.5 to 52.7 us at D = 0 and falls about one for one to
  25.9 to 36.6 us at D = 25 (answer + D stays near 51 up to D = 20). From D = 25 to 500 it stays
  at 25 to 43 us, most readings 27 to 35; at D = 1,000, 34.8 to 37.9 us, while LP 0's interrupts
  per trip rise from about 2.2 to 3.0. No sawtooth, so the GPU does not re-check on a timer.
  H's 53 us round trip (64 pairs per submission, like W1) is the D = 0 case. Reading: a blocked wait
  sees the value within a few us, and the write after it costs the rest. A wait followed by a kernel
  (the mailbox's case) was not tested.
- **REF**: a kernel polling host memory: 2.0 us round trip in all three runs, no interrupts.
- **LP 0 per operation** (W3): stream writes 1.10 to 1.15 interrupts and 1.76 to 1.78 DPCs; tiny
  kernels 0.34 to 0.37 interrupts and 0.17 to 0.24 DPCs.

`who_wakes` with HAGS on (`out-compare.txt`): two System threads run per piece of work instead of
E15c-diag's one (thread 1660, priority 16, dxgmms2.sys). Thread 1584 (priority 8) and thread 1592
(priority 16); their modules are not known without a HAGS-on trace.

Runs per unit of work, three runs (`final-k`, `-rep2`, `-rep3`; all rows in `out-compare.txt`):

| Kind | thread 1584 | thread 1592 |
|---|---|---|
| round trips (a wait and a write per trip), per trip | 1.62 to 1.87 | 1.02 to 1.98 |
| a write alone in its submission, per write | 0.12 to 0.17 | 0.13 to 0.18 |
| a kernel then a write, per submission | 0.97 to 1.00 | 0.99 to 1.00 |
| batches of 64 kernels, per batch | 3.97 to 4.81 | 4.86 to 5.31 |
| a polling kernel | not among the busiest threads | not among the busiest threads |

So both threads run about once for each stream memory op that follows other work, and rarely for a
write alone in its submission, which is fast. Reading, not shown: before each such op the GPU stops
until the CPU has handled an interrupt and run these threads, as for the copy-engine change with HAGS off (E15c-trace Result 3). Test: the
HAGS-on admin trace (`tools/admin_trace_hags.ps1`, trace A; owner's call).

C's per-op times, with an event recorded between the ops, also rose for same-engine pairs: kernel
then kernel 3.07 to 7.49 and 8.03 us; copy to host twice 4.96 to 8.03 us; copy to GPU twice 3.33 to
8.13 us. Two readings, not tested: the GPU now follows the CPU's enqueue calls (section 3: each call
costs about 5 us more and the work starts at once), or an event record costs like a stream write.
W3 shows kernels without events 4.1 to 4.5 us apart, which is the launch call's time. Test, in
E15d's probe: the same chains inside a CUDA graph (one launch call for the whole chain), and a W3
train with event records between kernels.

## 3. Every enqueue call costs about 5 us more (J)

| Call | HAGS off | HAGS on |
|---|---|---|
| tiny kernel launch | 1.34 to 1.35 us | 5.99 to 6.90 us |
| copy kernel launch | 1.40 | 6.52 |
| copy to host (8 KiB) | 0.88 to 0.89 | 5.64 to 5.71 |
| copy to GPU (8 KiB) | 0.92 | 5.56 |
| stream write | 0.54 | 4.65 |

And the work starts while the CPU is still queuing (W3: the first write shows 25 us before the
flush call). Reading, not shown: each call hands its work to the GPU at once, where with HAGS off
the driver may have held it until the flush (test: W3 with HAGS off). Why each call costs 5 us is not known; test: trace B of `tools/admin_trace_hags.ps1` (system
calls during `enqueue_cost`).

Queuing a whole layer costs the CPU more too (J's `enqueue_layer`, us per layer): the zero-copy
mailbox layer 5.2 to 21.7 and 26.2 (110 to 456 and 550 us per token of 21 layers); kernel, copy
kernel, copy kernel 4.1 to 18.5. The copy-engine mailbox layer went the other way, 35.7 to 24.6.

A2's rates (a thread on LP 4 enqueues as fast as it can): stream writes 339,399 to 34,277 per s;
one write per submission, then waiting for it, 30,628 to 109,689 per s; tiny kernels 365,436 to
147,315 per s (about one launch call each); copy-engine copies 24,678 to 176,138 per s.

## 4. Tokens (B): `out-compare.txt`

Quiet PC, base workers, median us per token, off to on: mailbox in a graph 8,646 to 9,900; mailbox
8,840 to 10,401; `host_func` 9,917 to 9,823; driver sync, zero copy 9,533 to 9,205; driver sync,
copy engines 10,850 to 9,888.

The mailbox: the tool's `signal+up` per layer (the GPU's flag to the CPU plus the CPU's value to the
GPU: one stream write and one stream wait; the sum does not depend on the clock offset, section 6)
went from 8.6 to 44.8 us in the graph and from 8.7 to 40.2 without: 32 to 36 us more per layer, 660
to 760 us per token. The tokens rose 1,254 and 1,561 us; the rest is not split (section 6).
Driver sync's `signal+up` went down, 37.7 to 15.1, and `host_func`'s 59.5 to 45.7.

Best cells, median us:
- HAGS on, quiet: driver sync with zero copy, 9,007 to 9,265 (three worker variants).
- HAGS on, background load: driver sync with zero copy, workers at high priority, 8,861 to 9,257.
- HAGS off, quiet: the mailbox in a graph, 8,613 to 8,670 (three worker variants).
- HAGS off, background load: the mailbox in a graph, workers at high priority, 8,584 to 8,609 with
  light load (6 or 8 threads).

## 5. `host_func`'s tail under load is the callback's ideal LP, not HAGS

In the noise runs, `host_func` had 69, 102, 58 and 154 slow tokens of 400 with HAGS on against 0, 3,
4 and 21 off; the cause named for most was "worker off CPU before its job" (66, 96, 49 and 101; in
the fourth cell 44 more were spread over several layers), the late workers on LP 14. Windows gives
the callback thread its ideal LP when the process starts (`out-compare.txt`):

| Run | HAGS off | HAGS on |
|---|---|---|
| quiet | 22 | 2 |
| noise | 3 | 13 |
| NVML | 11 | 21 |

With ideal 13 (on a worker's core, beside LP 12 and next to LP 14) the late workers sit on LP 14,
as with ideal 15 in E15c-diag; with ideal 21 (NVML runs, on) they sit on LP 20, as with ideal 11 on
LP 8 (NVML runs, off): 209 to 514 late starts (over 1 ms) per run on that LP against 239 to 418. With the ideal LP set by the probe,
off and on agree (`out-compare.txt`): ideal 3: 0, 3 and 32 slow against 1, 1 and 21; ideal 14: 7,
77, 155 against 7, 103, 167; ideal 15: 6, 82, 114 against 12, 99, 139; workers at high priority:
0 to 7 against 0 to 5. Ideal 13 itself was not run with HAGS off.

## 6. The probe's clock offset is less sure with HAGS on

`e15c_diag` lines up the GPU's clock with the CPU's using stream wait round trips; their error was
2.55 to 5.0 us over all token cells with HAGS off (3.1 or less on the quiet PC) and 15.6 to 26.2
us with it on (the `off err us` column), because each round trip
now takes about 50 us. Per-phase splits with HAGS on are therefore unsure by about 20 us; some come
out negative (driver sync's `signal`, -9.3 to -14.0 us on the quiet PC). Sums of a phase from the GPU
to the CPU and one back (`signal+up`) do not depend on it. Token times do not depend on it. Fix: calibrate
with the polling kernel (2 us), in E15d's probe.

## Still open

| Open | Test |
|---|---|
| Why a stream memory op after another op costs 17 to 26 us, one interrupt, two DPCs and two System thread runs | HAGS-on admin trace A (`tools/admin_trace_hags.ps1`; owner's call) |
| Why every enqueue call costs about 5 us more | HAGS-on admin trace B (system calls) |
| The modules of System threads 1584 and 1592 | HAGS-on trace's thread rundown |
| Event records between ops: 3 to 8 us | A W3 train with event records between kernels (E15d's probe) |
| The clock offset (16 to 26 us) | Polling-kernel calibration (E15d's probe) |
| Why the driver reports 1 async engine with HAGS on | Not needed for a rule; a note |
