# Lab notebook

Experiments run with this repository's code. Numbers are shared with the other
repositories; the full list is Alexandria's `EXPERIMENTS.md`.

---

## E15a: what this PC's RAM, GPU memory and PCIe link really do

**Date:** 2026-12-11. **Probe:** `bench/e15a.cpp`, version `e15a-2`.
**Raw data:** `results/E15a/run-1.jsonl` to `run-3.jsonl` (three runs, back to back).
**Code review:** `docs/reviews/E15a-code-review.md` (by a second model, of version `e15a-1`).
**Check of this entry:** `docs/reviews/E15a-results-check.md` (by a second model, of version `e15a-2` and these results).

### Question

Before building an engine, know the real speed of each road the data takes:
the CPU reading RAM, the GPU reading its own memory, copies across PCIe, and
the cost of handing a small result between CPU and GPU. The paper numbers are
upper bounds; the engine has to be planned on the measured ones.

### The PC (from the probe's `system` and `gpu_info` lines)

| Part | What the probe read |
|---|---|
| CPU | AMD Ryzen 9 5900X, 12 cores, 24 logical processors, two L3 groups of 6 cores, AVX2 |
| RAM | 2 x 16 GB DDR4, configured at 3600 MT/s, 64-bit modules in slots A2 and B2: two channels, so 57.6 GB/s on paper |
| GPU | RTX 4070, 12 GB, 192-bit bus, 46 SMs, 36 MB L2; memory clock 10,501 MHz at most (504 GB/s), but 10,251 MHz under CUDA load (P2 state): 492 GB/s on paper while working |
| Link | PCIe 4.0 x16 (NVML), about 31.5 GB/s raw per direction |
| Software | Windows build 26300, driver 610.88, hardware-accelerated GPU scheduling off, power plan Balanced |

The channel count is the probe's guess from the firmware's bank names (here
BANK 1 and BANK 3, in slots A2 and B2), so the guess (2) is right; on other
boards it may not be.

### Conditions

The owner closed most background apps for these runs. A process sample taken
just before the runs (outside the probe, so not in the raw data) showed Windows'
search indexer and an update worker each using about one logical processor.
The probe measured the whole PC's load while it slept: 6 to 12% busy at the
start of each run, 6 to 11% at the end. Every GPU test ran in the card's working
state (P2: SM clock 2,805 MHz of 3,120 at most, memory 10,251 MHz), at 42 to
51 °C, with no clock limits reported (`clock_reasons` 0x0).

### Results (median of each run; three runs)

**CPU reading RAM** (AVX2 reads of a 1 GiB buffer of random data, threads pinned one per core):

| Threads | Run 1 | Run 2 | Run 3 | GB/s |
|---|---|---|---|---|
| 1 (each of the 12 cores alone, 11 passes each) | | | | 30.9 to 35.9 |
| 1 | 32.9 | 33.8 | 34.0 | |
| 2 | 47.8 | 43.2 | 48.9 | |
| 3 | 51.0 | 50.5 | 48.6 | |
| 6 | 50.7 | 50.6 | 51.2 | |
| 12 | 50.0 | 48.5 | 50.4 | |
| 24 (both threads of every core): **unreliable**, see below | 46.8 | 48.3 | 48.6 | |
| 6, all in one L3 group | 45.5 / 43.5 | 45.5 / 44.7 | 46.2 / 45.2 | (group 0 / group 1) |

- **About 50 GB/s is this PC's RAM ceiling for reads, 87% of the 57.6 paper figure.** Three threads reach it.
- One core alone gets about 33 GB/s. No core is slow: all twelve fall between 30.9 and 35.9 GB/s.
- Threads inside one L3 group reach 43 to 48.5 GB/s (at 2 to 3 threads); spreading them over both groups reaches 48.5 to 51.
- These runs cannot say whether the second thread of each core helps. In the
  24-thread row the threads started 13 to 20 ms apart, and a pass takes about
  22 ms, so that row is unreliable. With every logical processor busy, some
  threads waited for background work to give up a core.

**GPU reading its own memory:**

| Test | GB/s, three runs |
|---|---|
| Kernel reading 1 GiB (5 kernels per timing) | 475.3, 475.3, 475.2 |
| Driver's GPU-to-GPU copy (read + write counted) | 449.5, 449.5, 449.5 |

475 GB/s is 96.6% of the 492 GB/s the memory delivers at its working clock, and
94.3% of the 504 GB/s spec. The GPU drops its memory clock a little for CUDA work
(P2 state); the probe now reports this.

**Copies across PCIe** (one copy, then wait; medians of three runs). "GPU time" is
the copy on the GPU's clock. "Wall time" runs from the call until the CPU knows the
copy finished.

| Size | Pinned, to GPU, GPU time | Pinned, wall time | Normal (pageable) memory, wall |
|---|---|---|---|
| 8 KiB (one token's hidden state in FP32) | 3.3 us | about 25 us | not used |
| 64 KiB | 5.4 us | about 26 us | not used |
| 1.5 MiB (one expert) | 62.7 us (25.1 GB/s) | 88 us (17.8 GB/s) | not used |
| 12 MiB (one layer's 8 experts) | 481 us (26.2 GB/s) | 527 us (23.9 GB/s) | 929 us (13.5 GB/s) |
| 256 MiB | 26.3 GB/s | 26.2 GB/s | 11.4 GB/s |

- **Pinned copies run at 26.3 GB/s, 83% of the raw link.** That is normal PCIe overhead.
- **Each small copy-and-wait costs about 22 us on the CPU side**, on top of the transfer itself. An 8 KiB copy takes 3.3 us on the GPU but 25 us of wall time.
- Copies from normal (pageable) memory run at 10 to 14 GB/s, about half speed. The engine must keep anything it copies in pinned memory.
- With pinned memory, GPU to CPU runs at the same speed as CPU to GPU. From
  pageable memory it is slower (12 MiB: 10.4 against 13.5 GB/s).
- Medians hide spread in the short copies: run 2's median for an 8 KiB copy
  was 45 us of wall time, against 24 to 25 us in the other two runs.

**RAM shared between the CPU and copies** (new test: 8 CPU threads reading RAM, 12 MiB pinned copies to the GPU from a ninth core):

| | Run 1 | Run 2 | Run 3 |
|---|---|---|---|
| CPU reads alone | 49.3 | 48.7 | 50.4 |
| Copies alone | 24.7 | 24.5 | 24.5 |
| CPU reads while copies run | 34.1 | 34.8 | 34.7 |
| Copies while the CPU reads | 16.4 | 16.6 | 16.5 |
| **Sum of the two at once** | **50.5** | **51.4** | **51.2** |

**This is the main finding.** Copies to the GPU read from the same RAM as the
CPU. With the CPU already reading at its ceiling, the two together reached 50.5
to 51.4 GB/s, about what the CPU reached alone (48.7 to 50.4). Each GB/s of
copies cost the CPU 0.83 to 0.95 GB/s of reads in these runs. So copying
experts to the GPU during a token is not free: it takes most of its bandwidth
from the CPU's own expert reads.

What this test does not show: where the shared limit sits (the RAM chips, the
memory controller or the chip's internal fabric), and what happens when the CPU
reads below its ceiling. It also counts copies over a window that includes
the CPU threads' warm-up pass and the short gaps between passes, when the CPU
was not reading; the check estimates this makes the copy speed during CPU reads
about 4% too high. Both are listed for the next version below.

**Handing work between CPU and GPU** (spin = the CPU busy-waits; blocking = the CPU thread sleeps until woken):

| Test | Spin, three runs | Blocking, three runs |
|---|---|---|
| 8 KiB up, tiny kernel, 8 KiB down, wait | 121, 100, 118 us | 159, 154, 156 us |
| One empty kernel, then wait | 33, 29, 29 us | 60, 59, 59 us |
| Back-to-back empty kernels, cost per launch | 2.1, 2.4, 2.0 us | |

- **A full hand-off costs about 100 to 120 us**, almost all of it in the Windows
  driver, not in moving bytes (the copies themselves take about 6 us on the GPU).
  **Corrected by E15c (below):** most of the cost is not the CPU's wait. Two
  8 KiB copies on the copy engines, queued between kernels in one stream, cost
  the GPU itself about 115 to 185 us per layer; done by a small kernel through
  pinned host memory, about 6 to 8 us. The driver's wait is the remaining 28 to
  35 us or so.
- Letting the waiting thread sleep costs more: about 30 us per wait for a single
  kernel, 37 to 55 us for the full hand-off.
- Launching kernels back to back costs only about 2 us each: the expensive part
  is waiting for the GPU, not starting work.

### What it means for the engine

The speed ceilings in Alexandria's R05 used paper bandwidths. With the measured
ones and the same placement (experts of 19 layers on the GPU, 21 in RAM):

| | R05 estimate | With E15a numbers |
|---|---|---|
| GPU: about 2,550 MiB per token | 5.3 ms at 504 GB/s | **5.6 ms** at 475 GB/s |
| CPU: about 255 MiB per token | 4.9 ms at 55 GB/s | **5.3 ms** at 50 GB/s |
| CPU and GPU in turns | 10.2 ms, about 98 tok/s | **11.0 ms, about 91 tok/s** |
| Fully side by side | 5.3 ms, about 190 tok/s | **5.6 ms, about 178 tok/s** |

These are still ceilings from bandwidth alone. Two measured costs come on top:

1. **Hand-offs (an estimate, not a measurement).** Each of the 21 layers whose
   experts are in RAM (R05's count) needs the hidden state sent to the CPU and
   the result sent back. Two measured costs bracket it: about 25 us per small
   copy-and-wait, so about 50 us for the two, and 100 to 120 us for a full
   hand-off with a kernel. 21 layers give **roughly 1 to 2.5 ms per token**,
   10 to 23% of the in-turns time. Both costs were measured with the CPU
   otherwise idle; under a real engine's load they may be higher.
   This is a target: fewer waits per token (batching layers, CUDA graphs, the GPU
   writing straight into pinned memory the CPU watches) is engine work worth doing.
2. **Copies take from the CPU's budget.** Moving hot experts onto the GPU while a
   token runs is not free: in E15a each GB/s of copies took 0.83 to 0.95 GB/s
   from the CPU's own reads. A cache that copies experts must count that cost.

Today the engine writes about 44 tok/s with drafting. E15b (a timeline of one
token, which loads the model) must show where the rest of the time goes.

### What the review changed

The second model's review of version `e15a-1` found no arithmetic errors, but
several tests measured something other than their names said. Fixed in `e15a-2`:

- The warm-up is 2 seconds of work instead of 5 kernels. An idle card sits in P8
  (210 MHz, PCIe gen 1); the first version measured it still waking up (229 GB/s).
- RAM timing: each thread stamps its own start and end; the main thread waits
  on a core not under test instead of spinning, when there is one. The
  single-core test now runs on every core, and the multi-thread rows take the
  core of logical processor 0 last.
  (The slow first core in the busy first runs did not repeat on a quiet PC.)
- 21 passes per multi-thread RAM row instead of 9 (11 per single-core row);
  buffers hold random data, not a constant.
- Copies are timed two ways (wall and GPU). The first version used GPU time only,
  which hid the driver's work for pageable memory.
- The hand-off and launch tests run with both wait modes and are named for what
  they measure (`launch_throughput` was `launch_back_to_back`).
- The probe reads the RAM speed, slot names and GPU clocks itself, and prints a
  `system` line, so runs from different PCs can be compared.
- The test of RAM shared between the CPU and copies was the review's first
  missing test.

### Found by the second check, to fix in `e15a-3` before the next run

- The 24-thread row: threads can start far apart when every logical processor
  is in use. Report it only when the start skew is small, or drop it.
- With 12 or 24 threads there is no free core, so the main thread is not pinned.
  It waits in `join()` (asleep), so the effect should be small.
- The RAM-and-copies test counts copies over the whole RAM row, including the
  warm-up pass and the gaps between passes. Count only copies inside timed passes.
- Every copy reads the same 12 MiB of the pinned buffer. It is probably read from
  RAM (1 GiB of CPU reads runs between uses), but the probe does not prove it.
  Rotate through the 256 MiB buffer.
- Also test the shared budget with the CPU reading below its ceiling (fewer threads).

Kept as known limits (in the code and in the review): only the first 64
logical processors on Windows; Linux topology not read; no Intel P/E core split;
any CUDA error ends the run; NVIDIA GPUs only.

### Next experiments from this one

- **Hand-off alternatives (proposed E15c, no model):** the GPU writing a flag
  into pinned memory that the CPU watches, CUDA graphs, one wait for several
  layers, and the same tests while all CPU threads are busy. Then hardware-
  accelerated GPU scheduling on (needs a restart: the owner's call).
- **Expert-sized CPU work:** chunks of 256 KB to 64 MB, the cost of waking 12
  threads for each layer, and a real 4-bit dequantize-and-multiply loop, to see
  whether the CPU part is limited by memory or by arithmetic.
- **Pinning big buffers:** how long registering several GB of RAM as pinned takes,
  how much Windows allows, and the GPU reading pinned RAM directly.
- **Duplex and overlap:** copies both ways at once, and copies during a kernel.
- **Waking from idle, and long runs:** the first copy after 1, 5 and 30 seconds of
  idle; clocks and temperatures over minutes of load.
- **Large pages and memory latency** per L3 group.
- **Free GPU memory under Windows:** how much the desktop keeps, which decides how
  many experts fit on the card.

---

## E15c, first piece: can the GPU wait on the CPU without the driver?

**Date:** 2026-12-11. **Code:** `bench/memops_check.cpp`. No model, under a second of GPU work.
**Check:** `docs/reviews/E15c-memops-check.md` (by a second model). Its bugs are fixed;
the numbers below are from the corrected test.

**Question:** the mailbox hand-off proposed in Alexandria's P01 (component C1)
needs CUDA stream memory operations: the GPU writing a number into pinned host
memory, and the GPU stream waiting until the CPU writes one. NVIDIA's CUDA 11.0
documentation said these could not be enabled outside Linux. Do they work here?

**Result (Windows build 26300, driver 610.88, RTX 4070, GPU idle in P8):**

- The old support flag (`CAN_USE_STREAM_MEM_OPS_V1`) reads 0. The current API's
  flags (64-bit operations, wait-NOR) read 1.
- `cuStreamWriteValue32` into pinned, mapped host memory: works.
- `cuStreamWaitValue32` on a flag in pinned host memory: works. With the queued
  work already sent to the GPU, the stream held for 20 ms until the CPU wrote the
  flag, then went on (8 of 8 runs).
- **Round trip** (the CPU writes a flag; the queued GPU wait sees it; the GPU
  writes back; the CPU sees the write; 1,984 timed trips per run): **median
  4.1 us, p90 4.3 us, slowest trip 9 to 19 us, in 7 of 8 runs.** In the other run
  the median was 23.5 us (slowest 304 us). The first version of the test, and the
  checker's 5 runs of it, showed the same two modes (4.1 us in 17 of 18 runs,
  about 23 us in one). The cause of the slow mode is not known yet.

For comparison: E15a's full hand-off took 100 to 120 us, but it also moved 8 KiB
each way and ran a kernel (about 6 us of GPU work). The round trip here is the
**signalling** only; it replaces the driver wait, which is most of the 100 us.
**Corrected by the main E15c run (below):** most of the 100 us (about 85 us)
was moving the 8 KiB through the copy engines; the driver wait is about 28 to
35 us of it. The slow mode matches a thread on logical processor 0.

**Two things learned on the way:**

- On Windows the driver collects queued GPU work and sends it only when
  something forces it. Without a stream query after queuing, the GPU never saw
  the waits and the test timed out.
- Windows resets a display GPU whose queue seems stuck for about 2 s (TDR; known
  Windows behaviour, not tested here). In the test, every wait can be released by
  one write (they wait for "at least" a value) and every synchronize polls with a
  deadline of at most 100 ms. An engine must never leave a wait pending between
  tokens.

**Fixed after the check:** the "held" test now sends the queued work to the GPU
before it looks (before, it could pass even if the wait did nothing); waits use
"at least" instead of "equal", so the release write really releases them; every
synchronize has a deadline; the first trip of each batch is no longer counted.

**Not measured yet (the rest of E15c; done below, except HAGS):** the round trip while the GPU runs
kernels and the CPU threads are busy; the hidden state moving through the
mailbox; the 23 us mode (which core the waiting thread runs on is the first
suspect); the same hand-off done with `cudaLaunchHostFunc` in a CUDA graph (how
KTransformers does it); hardware-accelerated GPU scheduling on.

## E15c: what a CPU-GPU hand-off really costs, and how to make it cheap

**Date:** 2026-12-11. **Code:** `bench/e15c.cpp` (probe `e15c-4`), summary by
`tools/e15c_summary.py`. **Raw results:** `results/E15c/run-1.jsonl` to
`run-3.jsonl`, every cell in `results/E15c/summary.md`. No model is loaded; about a
minute per run.
**Review:** `docs/reviews/E15c-code-review.md` (a second model read `e15c-3`
before the runs; what it changed is listed below). **Check:**
`docs/reviews/E15c-results-check.md` (a second model checked this entry against
the raw files; no wrong numbers, nine overclaims, all corrected here). Two smoke runs of earlier
versions (`smoke-e15c-1.jsonl`, `smoke-e15c-2.jsonl`) are kept because the review
cites them; their code was replaced and is not kept.

### Question

A hybrid MoE engine hands the hidden state (here 8 KiB) from the GPU to the CPU
and back at every layer whose experts are in RAM: 21 layers per token today.
E15a measured that hand-off at 100 to 120 us. Where does that time go, and which
way of doing it is cheapest on this PC?

### What was compared

One simulated token = 21 layers, each: GPU work, hidden state down, CPU work,
hidden state up. Strictly in turns: GPU and CPU never overlap here, unlike a real
engine.

- **Mechanism** (how each side learns the other is done):
  - `driver_sync`: the CPU waits on the driver every layer (what E15a measured).
  - `host_func`: the whole token is queued at once and the GPU stream calls a CPU
    function at each hand-off (`cuLaunchHostFunc`; how KTransformers does it).
  - `mailbox`: the whole token is queued at once; the GPU writes a flag in pinned
    host memory and then waits on a flag the CPU writes (stream memory operations).
  - `host_func_graph`, `mailbox_graph`: the same two, captured once as a CUDA
    graph and replayed.
- **Transport** (how the 8 KiB moves): `copy_engine` (`cuMemcpyAsync`) or
  `zero_copy` (a small kernel reads or writes pinned host memory directly).
- **Setting**: `signal_only` (a one-thread kernel, no CPU work) or `layer_like`
  (the GPU reads 64 MiB, about 146 us; 10 CPU threads read 12 MiB, about 255 us).
- **Placement**: `all_cores`, or `no_core0` (core 0 taken away from the whole
  process, the driver's threads included). Same 10 worker threads in both; the
  main thread is on logical processor 2.

Every hop checks all 8 KiB, and the final state is read back and checked: **all
120 cells passed** (277,200 hops in all).

### Conditions

- Same PC as E15a: Windows build 26300, driver 610.88, RTX 4070, HAGS off,
  power plan Balanced, CUDA context in its default ("auto") wait mode.
- Run 1 was quiet (background CPU 2 to 4%). Runs 2 and 3 overlapped with use of
  the PC (4 to 16%). In 12 of their `layer_like` cells the GPU clock had fallen
  (to 555 to 1,890 MHz) by the end; in 6 of those the GPU baseline roughly doubled
  (1.75 to 2.2 times), in the other 6 it stayed within 2%.
- **"Clean" cells**: GPU baseline before and after within 10%, and the GPU clock
  still above 2,700 MHz at the end. 104 of 120 cells. This rule was chosen after
  seeing the data (when the clock drops showed up). Every cell, clean or not, is
  in `summary.md`. 12 of the 16 excluded cells had a low clock; the other 4 are
  `signal_only` cells whose 2 us GPU baseline moved 12 to 25% at full clock (one
  of them in run 1).
- The order of the tests changed between runs: the mechanisms shifted and the
  processors were swept in a different order every run; the placement order was
  swapped in run 2 only.

### Result 1: logical processor 0 is slow at talking to the GPU, and only LP 0

Mailbox round trip (CPU writes a flag, the waiting GPU writes back, the CPU sees
it), median per run, three runs:

| Thread on | GPU from idle | GPU warm |
|---|---|---|
| LP 0 | 17.9 to 18.3 us | **22.6 to 23.4 us** |
| LP 1 (the other half of core 0) | 5.9 us | 4.0 to 4.1 us |
| LPs 2 to 23 | 5.8 to 6.0 us | 4.0 to 4.1 us |
| Not pinned | 5.8 to 18.0 us | 4.0 us |
| Not pinned, core 0 taken from the process | | 4.0 us |

- The same in all three runs, every repeat, whatever the order.
- **A CPU-only round trip (two threads, no GPU) on LP 0 is normal**: 0.09 to
  0.10 us, like LPs 1 to 11 (0.07 to 0.10 us; LPs 12 to 23 are on the other
  chiplet, 0.28 to 0.30 us). This control tests one thing (a spinning ping-pong
  with a thread on LP 4), so it does not rule out every other kind of slowness on
  LP 0; it does show that LP 0 talks to another core at normal speed.
- LP 0 is slower once the GPU is warm (22.6 to 23.4 us) than from idle (17.9 to
  18.3 us); every other LP is faster warm. Not understood.
- This probably explains the slow mode of the first piece: an unpinned thread
  sometimes runs on LP 0. The probe does not record where the unpinned thread
  ran, but run 1's unpinned round trip from idle (17.9 us) matches LP 0's.
- **Cause unknown.** One untested guess: Windows handles the GPU's interrupts on
  LP 0. Nothing here shows that this round trip raises interrupts at all.

### Result 2: most of the hand-off cost was the copy engines

GPU time per layer, 21 layers queued back to back with nobody waiting (GPU
events), clean cells:

| | `signal_only` | `layer_like` |
|---|---|---|
| GPU work alone | 1.9 to 2.2 us | 145.8 to 158.8 us |
| work + 8 KiB down + 8 KiB up, copy engines | 116.6 to 187.9 us | 267.9 to 327.1 us |
| work + the same, by a small kernel (`zero_copy`) | 8.4 to 10.1 us | 152.0 to 172.6 us |

- The two 8 KiB copies, in a stream with kernels, cost the GPU **about 115 to
  185 us per layer on the copy engines**, and by kernel about 6 to 8 us in
  `signal_only` (5.8 to 26.7 us in `layer_like`, per cell). On their own (E15a)
  such copies take about 3 us each. Why they cost so much more here is not
  known: the probe has no test that separates the bytes, the copy engines, and
  the switching between kernels and copies.
- **So most of E15a's hand-off was the copy engines, but not all.** In
  `signal_only`, the driver-wait hand-off costs 122 us per layer above the work
  with copy engines and 35 us with zero copy: about 85 us was transport. The
  remaining 28 to 35 us is the driver's wait and signalling, which the mailbox
  in a graph cuts to 3 to 11 us.
- The chain is not a floor for the copy engines: `driver_sync` with copy engines
  is often faster than the chain alone (its "above the chain" values run from
  -42 to +33 us). Queued back to back, the copies seem to cost more than when the
  CPU waits between them. Not understood.

### Result 3: the mechanisms (clean cells, median of the cells' medians)

Time per simulated token of 21 layers, and per layer above the GPU and CPU work:

| Setting | Transport | Mechanism | Token | Above work, per layer | Above the chain, per layer |
|---|---|---|---|---|---|
| `signal_only` | copy engine | `driver_sync` | 2,593 us | 122 us | -17 us |
| | | `host_func` | 3,052 us | 143 us | 8 us |
| | | `mailbox_graph` | 3,627 us | 171 us | 35 us |
| | zero copy | `driver_sync` | 773 us | 35 us | 28 us |
| | | `host_func` | 1,221 us | 56 us | 49 us |
| | | `host_func_graph` | 1,174 us | 54 us | 47 us |
| | | `mailbox` | 436 us | 19 us | 11 us |
| | | **`mailbox_graph`** | **265 us** | **10.6 us** | **3.4 us** |
| `layer_like` | copy engine | `driver_sync` (today's way) | **11,388 us** | 138 us | -18 us |
| | | `host_func` | 11,903 us | 164 us | 23 us |
| | | `mailbox_graph` | 11,936 us | 174 us | 47 us |
| | zero copy | `driver_sync` | 9,588 us | 42 us | 36 us |
| | | `host_func` | 10,235 us | 82 us | 76 us |
| | | `host_func_graph` | 10,083 us | 68 us | 62 us |
| | | `mailbox` | 8,913 us | 30 us | 24 us |
| | | **`mailbox_graph`** | **8,931 us** | **22 us** | **16 us** |

(Ranges for every row, and the rows left out here, are in `summary.md`.)

- **With the copy engines, nothing helps**: the mailbox is even slower than the
  driver wait. Queuing (or launching as a graph) a token of copies and stream
  waits costs the CPU 0.7 to 1.4 ms before the GPU starts (`enqueue` in
  `summary.md`), which is about the size of the gap in `signal_only`; in
  `layer_like` the gap (548 us for `mailbox_graph`) is smaller than its enqueue
  time (793 us), so the enqueue is not the whole story there.
- **With zero copy, the mailbox in a graph is the cheapest**: in `signal_only`
  it adds 3.4 us per layer above the GPU chain, close to the 4 us round trip
  measured alone. That is near the floor of the signal itself.
- **In `layer_like`, today's way against zero-copy `mailbox_graph`, matched by
  run and placement: 11,388 to 8,999 us, 10,647 to 8,910 us, 10,874 to 8,880 us,
  that is 16 to 21% less per simulated token.** Most of that is the transport:
  zero-copy `driver_sync` is 9.0 to 9.4 ms in the same three cells. The mailbox
  saves a further 0.05 to 0.53 ms there (up to 0.78 ms across all clean matched
  cells). The low end is below what these medians can separate (see Limits).
- **`host_func` (KTransformers' way) was slower than `driver_sync` in every
  clean zero-copy comparison here** (11 matched pairs), by 0.34 to 1.2 ms per
  token. Why is not tested. One difference is recorded: its CPU function ran on a
  driver thread that moved over 7 to 15 logical processors within one cell, LP 0
  and LP 1 included where the process allowed them. This says nothing about
  Linux, where KTransformers runs.
- Queuing a whole token costs the CPU 118 to 287 us (zero-copy mailbox, clean
  cells) and 47 to 118 us when a graph is replayed (`enqueue`). The graph makes
  the token faster in `signal_only` (436 to 265 us) but not in `layer_like`
  (8,913 against 8,931 us), where the GPU and CPU work hide the queuing.
- `all_cores` against `no_core0`: the medians are within the spread between
  runs once the waiting thread is off LP 0. The slow tokens (Result 4) were more
  frequent in run 1's `all_cores` cells; see there.

### Result 4: slow tokens, not explained

Selection chosen after seeing the data: the quietest cells (run 1, and run 3's
`no_core0` half).

- **Frequent slow tokens** (p90 at least 1.37 times the median, so more than 10%
  of tokens slow) appeared only in **zero-copy `layer_like` cells that queue the
  whole token at once**: 6 of 12 such cells (medians 8.9 to 10.2 ms, worst tokens
  30 to 44 ms). None in zero-copy `driver_sync` (0 of 3) or in any copy-engine
  cell (0 of 15). 4 of the 6 are run 1's `all_cores` cells, run back to back, so
  a placement effect or a passing disturbance cannot be told apart.
- **Single slow tokens** happened elsewhere too: worst tokens of 34 to 87 ms in
  two copy-engine `host_func` cells and 38 ms in a copy-engine `driver_sync`
  cell; 49 and 63 ms in two zero-copy `mailbox` cells whose p90 was normal.
- In the busier runs every kind of cell had some.

The probe keeps only percentiles, not each token, so it cannot say how often
this happens or why. If the frequent kind holds for the mailbox, it can cost
more than the mailbox saves (0.05 to 0.53 ms per token at the median).

### What it means for the engine (Alexandria P01, component C1)

1. **Move the per-layer hidden state with kernels through pinned host memory,
   not with copy engines.** The robust win: 1.2 to 2.4 ms per simulated token
    (zero-copy against copy-engine `driver_sync`, in every run and placement).
   Better still, the last GPU kernel of a layer can write its output straight
   into pinned memory, and the next one read from it.
2. **Keep the thread that waits for the GPU off logical processor 0.** Simplest:
   pin it, or take core 0 away from the engine's process.
3. **The mailbox in a CUDA graph is the cheapest signal measured** (about 11 us
   per layer above the GPU work when there is no other work, 22 us with the
   simulated work; zero-copy `driver_sync` is 35 and 42 us), but it waits on the
   slow-token question (Result 4).
   Zero-copy `driver_sync` is the safe choice until then.
4. **Hand-off estimate per token, updated**: E15a estimated 1 to 2.5 ms. Today's
   way measured 2.3 to 3.6 ms in this simulation (`layer_like`, copy engine,
   above the work). With zero copy and the mailbox: about 0.45 to 0.65 ms.

### Limits

- A simulation: no model, made-up GPU and CPU work, GPU and CPU strictly in
  turns. A real engine overlaps them, which changes how much a hand-off costs.
- One PC, one driver, Windows only. Stream memory operations are not documented
  for Windows: "worked on driver 610.88, build 26300", not "supported".
- 100 timed tokens per cell, one cell per run: medians support differences of
  tens of us per layer, not of a few us (for example `host_func` against
  `host_func_graph`). Nothing here supports a claim about rare slow tokens.
- The "above work" and "above the chain" columns are derived; they also absorb
  any change of GPU clock during the cell (`sm_mhz_after` records the clock at
  the end).
- The clean-cell rule was chosen after the runs.

### What the review changed (`e15c-3` to `e15c-4`)

- **Safety:** any timeout or CUDA error now ends the probe after releasing every
  GPU wait (before, a timeout went on to the next test and could hang the GPU);
  exit and Ctrl-C release the waits too; every wait outside the driver-wait
  mechanism itself has a deadline.
- **The overhead column** was split in two (above the work, above the chain), and
  the baselines are now taken just before each cell, with the GPU warmed, and
  again after it (before: once per setting, at whatever clock the GPU was in;
  one smoke run showed 147 against 300 us for the same kernels).
- **The data check** covers all 8 KiB of every hop and the final state (before:
  4 bytes).
- **Fairness:** the same 10 workers in both placements (before: 11 against 10,
  one on LP 0); where the `host_func` callbacks run is recorded; the time to
  queue a token is reported on its own; the test order rotates between runs.
- **Controls added:** the CPU-only round trip per processor, and the unpinned
  round trip with core 0 taken from the process.
- Not done: recording CPU time used per mechanism (the waiting thread spins in
  `mailbox`; the driver's wait mode is "auto"), and the review's suggested
  500-token runs for tails.

### Next

- **E15c-tails:** keep every token's time; 500 or more tokens per cell; HAGS off
  and on (on needs a restart, the owner's call). Settles Result 4.
- **LP 0:** read where Windows sends the GPU's interrupts (read only), and run
  the round trip with the GPU's interrupts moved, if that is possible without a
  driver change.
- **C1 in the engine:** the layer's last kernel writes to pinned memory itself,
  with no separate copy kernel.
