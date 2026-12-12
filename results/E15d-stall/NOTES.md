# E15d stall loop: what stops the probe for tens of milliseconds, and twice for a second

E15d's first noise run stopped once with "worker threads did not finish in 300 ms" (`results/E15d/NOTES.md`,
section 7). This repeats that setting for five hours, to catch it again and see what it is. No model load.

## How

- The setting that stopped: `e15c_diag --only-b --variants high_priority --cells ds,mg,kg,fg,dss,kgs,fgs
  --tokens 400 --noise 12h` (ten worker threads pinned to LPs 4 to 22, even, at Windows priority 10
  (`THREAD_PRIORITY_HIGHEST`); the main thread on LP 2; 12 unpinned threads at normal priority that spin
  30 ms and sleep 30 ms). One pass runs all seven cells, about 30 s. `tools/stall_loop.py` runs passes until
  the time is up. The display was asleep throughout (Windows logged the monitor as removed at 03:15:04, and
  no return during the loops); HAGS on; nothing else of ours ran; the status bar was stopped.
- **Loop 1**, 03:15:53 to 05:16:12: kept one summary line per cell, and the whole output of a failed pass only.
- **Loop 2**, 05:21:29 to 08:21:54, after three changes to the probe and the loop:
  - every slow-token record now carries its local clock time, and so does a failure;
  - when a GPU-side wait gives up, the probe first writes that token's whole record (`gpu_wait_gave_up`):
    per layer, when the GPU signalled, when the CPU saw it, when it released the GPU, each worker's time
    and time off the CPU, on one clock (the GPU's stamps moved to the CPU clock with the cell's first
    line-up; the clocks drift 5.3 to 6.8 ppm in the cell that failed, so late in a cell the two are about
    15 us apart);
  - the loop keeps every pass's records except the per-token ones (`loop2/passes.jsonl.gz`).
  The new record was checked against a known stall first: `--test-stall-ms 80` sleeps 80 ms in one CPU
  layer (index 2) of one token; the probe failed with the same words as loop 1's failure, "a GPU-side wait
  gave up (layer 3)", and its record showed the layer's thread off the CPU for 93 ms (the sleep, rounded up
  by Windows' 15.6 ms timer), the release at 94.4 ms and the GPU's next layer starting at 51.2 ms (a check
  run, not kept).
  Loop 2 ran this source before its version string was raised (its records say `e15c-diag-15`; the build's
  hash is in `loop2/probe-sha.txt`).
- Windows' event logs were read after each loop, not during it. The times of two recurring events are kept
  (`powershell-starts.txt`, `blocked-process.txt`, below); `lp-interrupts-idle.txt` is a snapshot of
  interrupts per LP taken after loop 2. All numbers here come from `python tools/stall_tables.py`
  (`out-tables.txt`) unless said otherwise.

Words: a **slow token** takes over 1.5 times its cell's median (the medians are 6.2 to 9.9 ms); a **long token** takes over 20 ms.
**Off the CPU** is a thread's wall time minus its own CPU time: preempted, waiting, or an interrupt on its LP.

## 1. The numbers

| | loop 1 | loop 2 |
|---|---|---|
| passes / cells / tokens | 244 / 1,703 / 681,200 | 363 / 2,540 / 1,016,000 |
| failed passes | 1: "a GPU-side wait gave up (layer 3)" (pass 23, started 03:26:46) | 1: the same words, layer 9 (pass 162, 06:42:37.934) |
| long tokens | 22 cells had one | 42 (the failed one included) |
| a second or more | 1: 1,075.2 ms (pass 90, `driver_sync+side`) | 1: 1,161.9 ms (pass 120, `driver_sync`, 06:21:26.449) |
| "worker threads did not finish in 300 ms" | 0 | 0 |

So E15d's 300 ms stop did not come back in 607 passes (4,243 cells), but the same kind of event did, at
other sizes. In the `kg`, `kgs`, `fg` and `fgs` cells a GPU kernel waits for the CPU's layer and gives up
after 50 ms, so a CPU stall over 50 ms fails the pass there; in the other cells it only makes a long token.

## 2. The failure in loop 2: one worker on LP 8 off the CPU for 64 ms

Pass 162, `fused_mailbox_graph+side`, token 355. At layer index 8:

- the GPU signalled at 2,473 us into the token and the CPU saw it at once (2,459 us: the clocks' 15 us drift);
- the ten workers started together (0.5 us apart); the slowest, on **LP 8**, took 64,545 us (a worker's job
  usually takes about 0.26 ms), of which **64,453 us off the CPU**, in the middle of its job;
- the layer's own thread stayed on the CPU (off it -11 us, that is, not at all), and the dispatcher's largest
  gap while waiting was 6 us; the release came at 67,009 us;
- the GPU's wait had given up at about 52,500 us (its next layer's work is stamped at 52,622 us).

So the CPU side was late, and the reason is one thread: Windows did not run a pinned priority-10 worker on its
LP for 64 ms. Loop 1's failure has the same words and no record; it was probably the same kind of event.

## 3. Long tokens: mostly one LP

Of loop 2's 42 long tokens, by cause (`slow_token` records) and LP:

| cause | LP 8 | other LPs |
|---|---|---|
| a worker started its job late (it was off the CPU) | 20 | 4 (LP 16: 3, LP 4: 1) |
| a worker went off the CPU during its job | 9 (the failure included) | 3 (LPs 6, 10, 16) |
| the layer's thread or the main thread off the CPU | | 6 (LP 2) |

In the long tokens, the mid-job stops on LP 8 lasted 14.8 to 28.0 ms, and once 64.5 ms; the late starts on
LP 8 came after 13.1 to 49.6 ms off the CPU. That is one to three of Windows' 15.6 ms clock ticks, as when
another thread is given the LP for a time slice or two. The same holds below 20 ms: of all slow
tokens, 73 of 88 "late start" and 23 of 42 "mid-job" ones are on LP 8; of the 687 worker starts over 1 ms
late, 195 are on LP 8 and 255 on LP 14 (LP 14's stay short). E15d's `gap_watch` already saw this: its only
gaps of 15 and 25 ms were on LP 8 alone.

LP 8 is not where devices interrupt: idle, it took 240 interrupts and 11 DPCs per second, among the fewest
(LP 0: 1,707 and 321; `lp-interrupts-idle.txt`). What takes it is not known. A likely kind (not tested):
Windows raises a ready thread that has waited a few seconds, or one woken by I/O, above priority 10 for a
time slice, on its preferred LP; a thread of another program whose preferred LP is 8 would do this. With 12
noise threads and our 11 pinned threads, few LPs are free, so other programs' threads wait more than usual.

## 4. What lines up in time

The motherboard vendor's utility starts a PowerShell WMI query every 30 s (E15d; 364 starts in loop 2, 361 of
the intervals 30 s), and a program's background process is started about once a minute and blocked by
Windows' exploit protection, logged 1.2 s after the whole minute (174 of 181 minutes). Against the 42 long
tokens:

- **Within 1 s after a utility start: 7 tokens in 5 episodes** (tokens under 2 s apart counted once: 39
  episodes), where an even spread gives 1.3 episodes (5 or more: P = 0.011). Within 5 s: 12 tokens against
  7.0 (P = 0.053, tokens counted one by one: not significant). Two windows were tried, both taken from E15d,
  which found a much stronger link for 1 to 5 ms stops (32 of 47 in its 5 s windows, about 8 expected). So
  some long tokens line up with the utility's query, just after it starts; most do not.
- **Within 10 ms after a whole minute: 3 tokens** (06:10:00.004, 06:14:00.008, 08:09:00.007), where an even
  spread gives 0.007 (P = 6e-8). Something runs at the start of the minute; the once-a-minute process start
  (blocked at :01.2) is a candidate, not shown. This pattern was found after looking at the data, and all
  three also fall within 5 s after a utility start (the utility's phase drifts through the night), so the
  two groups are not independent.
- **30 of 42 are neither** within 5 s after a utility start nor at a whole minute; nothing in the logs lines
  up with them.

## 5. Two stalls of a second, both waiting in the driver

- **Loop 2, 06:21:26.449, `driver_sync`:** the GPU finished layer 16 on time; the main thread, which waits
  for the GPU inside `cuStreamSynchronize`, was off the CPU for 1,152.9 ms of that wait. In other tokens it
  stays on the CPU while waiting (it spins: the probe sets no wait mode, and CUDA's default spins when there
  are fewer CUDA contexts than logical processors, as here, by NVIDIA's documentation), so here either the wait
  went to sleep in the kernel or Windows kept the thread off LP 2. The token ended at about 06:21:27.611; **a utility PowerShell
  start is logged at 06:21:27.602, 9 ms before.** That start was on its 30 s schedule (29.93 s after the one
  before).
- **Loop 1, pass 90, `driver_sync+side`** (waiting in `cuEventSynchronize`): 1,075.2 ms, with no record. Its
  token started at about 03:59:59 to 04:00:02 (from where this cell's slow tokens fall in loop 2's passes),
  so the stall ended about 04:00:00 to 04:00:03; no utility start falls then, but a whole minute (04:00:00)
  and a blocked process (04:00:01.235) do.

Both are driver waits. The polling cells, where the CPU polls memory, had nothing near a second: their
longest recorded token is 70.3 ms (loop 1's failed token has no record; the CPU's own limits, 200 and
300 ms, did not fire). One explanation fits the first stall: CUDA's wait went to sleep in the kernel, the
GPU's "done" did not wake it, and it woke when another program's activity made the GPU stack look again,
the PowerShell window here (with the display asleep, nothing else drew). That is a hypothesis: one event,
and with 5,460 event-log entries in loop 2's three hours (one every 2 s), some entry falls within 10 ms of
a given moment about 1% of the time.

## What it means

1. **A pinned worker can lose its LP for 13 to 65 ms, and on this PC mostly LP 8.** Priority 10 does not
   protect it. For the engine (Tonghe): a layer that waits for all workers waits for the slowest, so either
   keep the hand-off able to wait that long (a GPU-side wait must be relaunched, as E15d said), or let other
   workers take over a late worker's share. Avoiding LP 8 may help on this PC; not tested.
2. **A driver wait can sleep for a second.** The polling hand-offs did not; another reason to keep them.
3. Some long stops line up with other programs' periodic work (just after the utility's query starts, or at
   a whole minute); most line up with nothing in the logs.

## Still open

| question | test |
|---|---|
| What runs on LP 8 | an admin trace with context switches across a loop (owner's call); without admin: the same loop with the workers off LP 8, to see whether long stops fall or move |
| Why a driver wait slept 1.15 s, and whether the PowerShell start woke it | an admin trace with GPU events across a loop (owner's call); a loop with the display on (owner's call) or with a second GPU program drawing frames (`--gpu-noise`), which should end such sleeps within a frame |
| What runs at whole minutes | the same trace |
| E15d's 300 ms stop | not seen again in 607 passes |

## Limits

- One PC, one night, display asleep, HAGS on, one setting (12 heavy noise threads, priority-10 workers).
- Loop 1 kept no records for clean passes, so its long tokens have no causes or times.
- The timing tests are counts against an even spread, chosen after the E15d results (the utility) or after
  looking at this data (whole minutes); they show coincidence, not cause.
- The causes above are the probe's own measures (wall time against the thread's CPU time); what ran instead
  is inferred, not traced.
