# E15c-trace: running notes (the admin trace, HAGS off)

Date: 2026-12-11, 21:38:53 to 21:40:31 local (98.4 s of trace). Run by the owner from an elevated
PowerShell with `tools/admin_trace.ps1`. Lost buffers 0, lost events 0 (`out-tracestats.txt`).

Kernel flags: PROC_THREAD, LOADER, INTERRUPT, DPC, CSWITCH, DISPATCHER, IPI, IDLE_STATES. No stacks,
no sampled profile. The .etl names every process on the PC, so it stays outside the repository; only
numbers taken from it, and the analysis scripts (`tools/admin_trace/`), are here.

Conditions: HAGS off (`HwSchMode` 1), Balanced power plan, driver 610.88. **Windows Task Manager was
open** (started 17:48, so also during E15c-diag's `h-3` at 20:15 and `final-h-idle` at 20:48). It and
the WMI provider wake a kernel worker thread (System, starts in ntoskrnl.exe) about once a second.

## Where each probe sits in the trace (`marks.txt`; trace start = 21:38:53.359)

| Probe | Trace time |
|---|---|
| `lp0_poll --idle-trace` | 3.27 to 25.07 s |
| `who_wakes` | 28.07 to 56.22 s |
| `e15c_diag --only-b --variants base --cells hf,mg --noise 12h --tokens 200` | 59.22 to 78.17 s |
| `e15c_diag --only-b --variants callback_ideal_14 --cells hf --noise 24 --tokens 200` | 81.17 to 94.75 s |

Inside `lp0_poll` and `who_wakes`, the phase windows were read off the 100 to 200 ms bins
(`out-lp0-bins.txt`, `out-ww-bins.txt`) by the order the probes run their phases; they are hard-coded
in the scripts. They are 0.2 s narrower than the probes' own 2 s windows, to stay clear of the
changes between phases.

## Two facts about the trace format, tested

`fmt_tests.py`, `out-fmt-tests.txt`, on the ideal-14 run's window (81.17 to 94.75 s). A first check
during the analysis used the alternating-copies window and gave 90,474 against 0; its output was not
kept, and the numbers below replace it.

- **Interrupt and DPC timestamps mark the END of the handler.** A DPC cannot start while a handler
  runs on its CPU. Read as start times, 58,486 of 99,732 DPCs would start inside a handler on their
  CPU (57,797 by more than 1 us). Read as end times, 1,385 would, all exactly 1 us before the
  handler's end: the dump's rounding to whole microseconds (a DPC that starts as the handler ends).
- **CSwitch's IdealProc is the OLD thread's ideal processor.** As the old thread, each thread keeps one
  value: worker pinned on LP 14 (tid 46484): 14 in 1,826 of 1,828 switches out (2 show 4, from before
  it was pinned); the callback thread: 14 in 5,441 of 5,443 (2 show 22, from before the probe set it);
  161 of the 178 threads with at least 100 switches show one value. As the new thread, none of the 178
  does.

## A. LP 0 (`out-lp0-trip.txt`)

With the probe on LP 0, each trip brings one GPU interrupt (vector 129, dxgkrnl.sys) to
CPU 0, plus 1.03 DPCs:

| Phase | GPU interrupts/s | interval (= trip) | handler | DPC per trip | rest |
|---|---|---|---|---|---|
| LP 0, from idle, 0 to 0.8 s | 49,082 | 17.0 us | 13.0 us | 0.5 us | 3.5 us |
| LP 0, from idle, 1.0 to 2.9 s | 37,286 | 22.0 us | 17.0 us | 0.7 us | 4.3 us |
| LP 0, warm | 38,800 | 23.0 us | 12.0 us | 0.7 us | 10.3 us |
| LP 2, from idle, 0 to 1.8 s | 45,818 | 16.0 us | 15.0 us | (0.15 DPC per interrupt) | |
| LP 2, from idle, 1.95 to 2.85 s | 42,933 | 19.0 us | 19.0 us | | |
| LP 2, warm | 47,985 | 16.0 us | 15.0 us | | |

- The 1-second change on LP 0 is the **interrupt handler getting longer** (13 to 17 us); the count
  stays one per trip.
- With the probe on LP 2 (170,000 trips/s), CPU 0 runs the GPU's interrupt handler almost back to
  back: 43,000 to 48,000 per second, 15 to 19 us each (about 70 % of CPU 0 or more).
- The LP 2 probe's own slowdown (4.1 to 5.6 us at 2.0 s, while NVML moved P3 to P5) comes with the
  handler going from 15 to 19 us at the same moment.
- When LP 0's jump comes: about 0.9 s into the phase in this trace (the 9.6 s bin of
  `out-lp0-bins.txt`; the phase starts at about 8.75 s), 1.4 s (`h-3`), 1.6 s (`final-h-idle`); each
  time 0.2 to 0.4 s (one or two 200 ms readings) before NVML first reports P5, with NVML still at P2
  at the jump itself. So it moves with the GPU's power state, not a fixed time; the state change is
  inferred, NVML does not show it.
- A 50 ms look at the jump (9.30 to 10.10 s; its output, `jump.txt`, was not kept) showed the same
  three DPC routines at the same rates, and a Task Manager / WMI burst on a kernel worker thread at
  9.45 to 9.55 s (Task Manager refreshes every second, so a burst precedes any moment by under a
  second; it probably also reads the GPU's state). `out-lp0-bins.txt` (100 ms, two busiest DPC routines) shows
  the same routines either side.
- **Not explained: the warm phase.** The handler is short (12 us), yet each trip has 10.3 us outside
  the handler and DPC, against 3.5 to 4.3 us from idle. On LP 2, warm and from-idle trips are the same
  (4.0 and 4.1 us). Test: per-trip timestamps inside the probe (time of write, time the flag is seen,
  and holes in the polling loop where an interrupt took the LP), which needs no admin rights.

## B. The second interrupt stream (`out-ww-table.txt`)

On each LP other than 0, who_wakes' interrupt count ≈ the trace's **wake-ups from idle** on that LP
plus its device interrupts. Examples: write_each_submitted LP 11: 18,252 vs 17,426 + 20; kernels_64_
batched LP 10: 17,852 vs 18,076 + 7; poll_kernel_trips LP 7: 2,221 vs 1,499 + 708. In the busy kinds,
73 to 99 % of those wake-ups are the graphics scheduler's thread (C); in the round trips 35 and 62 %. The trace's IPI events record
only generic-call IPIs ("PACKET READY", about 15,000 in 29 s), so the kind of interrupt that wakes an
idle LP is not seen directly; one interrupt per wake-up from idle is what the counts show.

## C. The System thread that runs per piece of GPU work (`out-readiers.txt`, `out-chain.txt`)

- Thread 1660 (System, priority 16) starts in **dxgmms2.sys** (rundown event T-DCStart), Windows'
  graphics memory manager and GPU scheduler. No symbols were loaded, so the routine is not named.
- Who wakes it, per second:

| kind | our submitting thread | the GPU interrupt's DPC | other |
|---|---|---|---|
| round_trips (2,703 submissions/s) | 2,691 | 131 | 196 |
| write_each_submitted (33,552) | 32,346 | 846 | 138 |
| kernel_each_submitted (34,575) | 33,704 | 847 | 149 |
| kernels_64_batched (5,853 batches/s) | 17,464 | 2,114 | 146 |
| kernels_64_batched_events | 16,552 | 2,747 | 150 |
| copies_64_batched_d2h_only (5,487) | 5,457 | 110 | 215 |
| copies_64_batched_d2h_h2d (413 batches, 26,830 copies/s) | 958 | 24,312 | 156 |
| poll_kernel_trips | 3 | 203 | 224 |
| write_each_submitted again (29,969) | 30,049 | 1,156 | 117 |

  So it runs **when work is sent** (woken by the sending thread, once per submission), and, for copies
  that alternate engines inside one batch, **when each piece completes** (woken from the interrupt's
  DPC), to send the next piece to the other engine. Batches of 64 kernels wake it about 3 times per
  batch (not explained; the CUDA driver may split a batch).
- **One alternating copy, step by step** (46.9 to 48.7 s, 46,025 chains, medians): GPU interrupt
  handler 15 us; handler end to the thread readied (in the DPC) 3 us; readied to running 4 us (woken
  from idle); it runs 9 us; its end to the next interrupt's end 19 us, so the next interrupt starts
  about 4 us after it finishes. Period 35 us (p10 34, p90 45). That is the 30 to 42 us per engine
  change measured on the GPU in E15c-diag Part C: almost all of it is this CPU loop.

## D. host_func, per layer (`out-hf-chain.txt`)

The callback thread is not woken by the DPC. The DPC wakes another CUDA driver thread in our process
(4,475 of 4,620), and that thread wakes the callback:

| step (medians) | ideal-14 run | base run |
|---|---|---|
| handler end to driver thread readied | 3 us | 4 us |
| readied to running | 6 us | 7 us |
| its run to callback readied | 4 us | 4 us |
| callback readied to running | 6 us | 7 us |
| handler end to callback running | 19 us (p90 27) | 22 us (p90 28) |
| the handler that starts the chain | 18 us (p10 16, p90 23) | 18 us (p10 16, p90 24) |
| handler start to callback running | 38 us (p10 33, p90 49) | 41 us (p10 35, p90 50) |

E15c-diag: about 35 us per layer before the CPU work starts (quiet PC, no trace). These runs had
background load and the trace's cost: same size, not the same microsecond. All GPU interrupts
(vector 129) on CPU 0 in each window (`out-hf-chain.txt`): handler median 18 us (base, p90 33) and
15 us (ideal 14, p90 31). An earlier figure here (21 and 19 us) came from a looser selection and was
not kept. The handler before each chain (18 us) is longer than the ideal-14 window's median: not
explained.

## E. Where Windows runs the callback thread (`out-cb-place.txt`)

Callback thread: base run ideal LP 11 (assigned by Windows), second run ideal LP 14 (set by the
probe). "Our workers" = the ten threads of our process with at least 95 % of at least 100
switch-ins on one even LP 4..22 (pinned); the background-load threads move between 14 to 23 LPs.
An earlier version of the script called every thread of our process on an even LP a worker; the
numbers below replace it.

- **The wait boost, seen directly**: 4,620 of the callback's 4,624 ready events in each run carry
  AdjustReason "Unwait", AdjustIncrement 1. At switch-in it runs at 9 in 4,556 of 4,624 (base) and
  4,582 (ideal 14); in preemptions, 1,051 of 1,058 and 666 of 668.
- **An LP is idle when it is readied: it almost always runs on an idle LP.** 3,542 of 3,605 (base)
  and 3,919 of 3,940 (ideal 14). In all, 3,552 (76.8 %) and 3,928 (84.9 %) of wake-ups ran on an
  idle LP.
- **No LP is idle: it preempts a thread of lower priority.** 996 of 1,058 preemptions (base) and 653
  of 668 (ideal 14) came with no LP idle. The displaced threads ran at 8 or lower (base: 8, 7, 6, 0;
  ideal 14: almost all 8).
- Ideal 14: the preemptions land on LP 14 and push the pinned worker there off (620 of 4,624;
  606 with no LP idle).
- Ideal 11 (base), no LP idle, by the priority of LP 11's thread at the ready event: 6 or 7, it
  took LP 11 (119 + 33 = 152); 8 (still below the callback's 9), it did NOT take LP 11: LP 8 (494,
  displacing the worker pinned there, at 8) or LP 9 (289, displacing threads at 0, 6, 7, 8). So
  "preempt the ideal LP if its thread is lower" does not describe it. Which LP Windows picks among
  several lower-priority LPs is not settled by this trace.
- Reading (the trace has no worker late starts to check it against): the late starts of E15c-diag
  come from the wait boost, the callback at 9 outranking workers at 8 when every LP is busy. Workers
  at THREAD_PRIORITY_HIGHEST (10) are above it, which fits that fix working in E15c-diag.

## Still open after the trace

- LP 0 warm: 10.3 us per trip outside the handler (A). Test named in A.
- Why the handler grows from 13 to 17 us 0.2 to 0.4 s before NVML reports P5. Reading: the handler
  reads GPU registers over PCIe, and those reads are slower in the lower state. Not tested.
- Which LP Windows picks for the callback among several running lower-priority threads (E: ideal 11,
  it went to LP 8 or 9).
- Why batches of 64 kernels wake the scheduler thread about 3 times per batch (C).
- Task Manager was open for this trace and for two E15c-diag runs. E15c-hags ran without it.
- The handler before each host_func chain is 18 us, longer than the ideal-14 window's median (15 us) (D).
