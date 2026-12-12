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
  18.3 us); every other LP is faster warm. Not understood. (E15c-diag narrows
  it to a short window just after idle; still open.)
- This probably explains the slow mode of the first piece: an unpinned thread
  sometimes runs on LP 0. The probe does not record where the unpinned thread
  ran, but run 1's unpinned round trip from idle (17.9 us) matches LP 0's.
- **Cause unknown.** One untested guess: Windows handles the GPU's interrupts on
  LP 0. Nothing here shows that this round trip raises interrupts at all.
  (Cause found in E15c-diag, Result 2: the guess was right.)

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
  the switching between kernels and copies. (E15c-diag, Result 3: the
  switching between engines; each switch runs a CPU-side Windows thread.)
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
  token. Why is not tested. (E15c-diag, Result 4: about 35 us per layer before
  the CPU work starts, consistent with a thread wake-up.) One difference is recorded: its CPU function ran on a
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
this happens or why. (E15c-diag, Result 1: one of our threads off the CPU when it
should have run; other threads and the CUDA driver's callback thread took its LP.) If the frequent kind holds for the mailbox, it can cost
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
  and on (on needs a restart, the owner's call). Settles Result 4. (Done for
  HAGS off as E15c-diag; HAGS on is now E15c-hags.)
- **LP 0:** read where Windows sends the GPU's interrupts (read only), and run
  the round trip with the GPU's interrupts moved, if that is possible without a
  driver change.
- **C1 in the engine:** the layer's last kernel writes to pinned memory itself,
  with no separate copy kernel.

## E15c-diag: why E15c's surprises happen

### Question

E15c left four results it could not explain:

1. slow tokens;
2. logical processor (LP) 0 slow at talking to the GPU;
3. the copy engines costing far more in a chain than alone;
4. `host_func` slower than `driver_sync`.

Two smaller ones as well: LP 0 faster from an idle GPU than from a warm one, and
the CPU taking 0.7 to 1.4 ms to queue one copy-engine token. The rule for this
entry is the owner's: no surprise is left as "not understood". Each one gets a
test that names its cause, or the exact test that would.

### How

New probes, no model loaded. All are in `bench/`; results are in
`results/E15c-diag/`. The working notes are in `results/E15c-diag/NOTES.md`,
with every run in the order it was made and every wrong turn. Every number below
comes from the last pass, made with checked code (`final-*` files), except the
row marked "first batch", which comes from `NOTES.md` (an earlier version of
the probe).
`tools/e15c_diag_tables.py` prints all the tables.

- `e15c_diag.cpp` has six parts:
  - **A:** a GPU round trip (stream wait, then stream write) pinned to one LP at
    a time, while Windows' own per-processor counters run (interrupts/s, DPCs/s,
    % interrupt time).
  - **A2:** which kind of GPU work raises those interrupts.
  - **C:** GPU events between every operation of eight kinds of chain.
  - **B:** E15c's simulated token, now with every layer timed:
    - three GPU timestamps per layer from the GPU's own clock: work done, copy
      to the host done, GPU resumed;
    - the GPU clock lined up with the CPU's before and after each cell, as a
      line (drift 1 to 4 ppm, error at most 5 us);
    - for each of our threads, when it ran and how long it was **off the CPU**
      (wall time minus its own CPU time).

    Each slow token (over 1.5 times the cell's median) gets one named cause,
    or "unexplained". B also runs under background load on purpose: CPU
    threads, and a second program drawing frames on the GPU.
  - **E:** round trips in 100 ms slices, with the GPU's power state.
  - **F:** a second stream's operations while stream 1 works.
- `lp0_poll.cpp`: the round trip without the GPU's command queue (a kernel
  polls host memory). This is the intervention for LP 0.
- `concur_check.cpp`: does work in a second stream run beside the first
  stream's? Answered on the GPU's clock.
- `enqueue_cost.cpp`: what queuing each kind of operation costs the CPU.
- `who_wakes.cpp`: which threads on the PC run for each hand-over to the GPU,
  from the system's own process list.

The PC is as in E15c: Ryzen 9 5900X, RTX 4070, driver 610.88, Windows build
26300, HAGS off (registry setting `HwSchMode` 1), Balanced power plan. The owner
was away and background CPU was 0.85 to 8.75%. Core parking was checked first: off on mains power, all LPs unparked.

The code was checked four times by fresh models that had not written it
(`docs/reviews/E15c-diag-*.md`). What they changed is at the end of this entry.

### Result 1: slow tokens. Cause: one of our threads was off the CPU when it should have run

1,877 slow tokens across all the final B runs, including the cause tests below.
Every one got a named cause, and none was left "unexplained":

| Cause | Slow tokens |
|---|---|
| a worker was off the CPU before its job started | 1,372 |
| a worker was off the CPU during its job | 170 |
| spread over layers (no one layer held half the excess) | 276 |
| the thread doing the layer's CPU work was off the CPU | 28 |
| the main thread was off the CPU while waiting or launching | 12 |
| smaller causes: end late 10, callback thread late 5, up late 3, CPU work slow while running 1 | 19 |

Every late worker start over 1 ms, in every final B run, had the worker off the
CPU: 5,746 of 5,746. The thread that hands out the jobs was never the late one.
The detector measures time off the CPU, not who took the LP; 276 slow tokens
(15%) were spread over several layers with no one thread named. Who took the LP
is shown below by interventions: thread priority, and where the driver's thread
is placed. E15c's frequent slow tokens in quiet zero-copy mailbox cells did not
come back in this pass: 0 of 500 in both quiet mailbox cells.

**Who pushes the worker off: under background load, the load's threads.** Our
workers run at normal priority, like most threads. Raising them to
`THREAD_PRIORITY_HIGHEST` removed nearly all slow tokens (400 tokens per cell):

| Background load | normal priority: slow in mailbox_graph / mailbox / host_func / driver_sync | `THREAD_PRIORITY_HIGHEST` |
|---|---|---|
| 8 light threads | 1 / 1 / 0 / 1 | 0 / 0 / 0 / 0 |
| 24 light threads | 3 / 2 / 3 / 0 | 0 / 0 / 0 / 0 |
| 6 heavy threads | 2 / 3 / 4 / 3 | 0 / 0 / 0 / 0 |
| 12 heavy threads | 19 / 24 / 21 / 20 | 0 / 0 / 2 / 0 |

The background threads did not lose time to this: their wake-ups per second
were the same with our threads at either priority (5,089 against 5,087 for 8
light threads; 15,754 against 15,813 for 24; 95 and 95; 189 and 189). But no
load here needed more than the 13 or so LPs we leave free, so the cost to other
programs under heavier load is not measured.

**In `host_func`, the CUDA driver's own callback thread does it, and where it
lands is set per process run.** In `host_func`, each layer's CPU work runs on a
driver thread that is woken for each layer. That thread has normal priority,
like our workers. Windows gives it an "ideal" LP once per process run, and it
then pushes off the worker on or next to that LP:

| Run | Callback's ideal LP | Late worker starts land on | host_func slow |
|---|---|---|---|
| first batch (superseded code), background load | 15 | LP 14: 769 of 773 (24 light) | 37 / 65 / 28 / 145 (8 light / 24 light / 6 heavy / 12 heavy) |
| final quiet run | 22 | LP 20: 19 of 21 | 15 of 500, quiet PC |
| final NVML runs, 12 heavy | 11 | LP 8: 238 to 418 per cell | 124 to 181 |
| final background-load run | 3 (no worker near) | none on the callback's LP | 0 / 3 / 4 / 21 |

The cause test sets the callback thread's ideal LP from inside its first
callback, then runs the same cells (`final-b-callback_ideal_*`, 400 tokens):

| Ideal LP set to | quiet: slow, median | 24 light: late starts on LP 14, slow, median | 12 heavy: on LP 14, slow, median |
|---|---|---|---|
| 14 (a worker's LP) | 7, 10.2 ms | 976, 77, **26.3 ms** | 490, 155, 18.0 ms |
| 15 (that core's other half) | 6, 9.8 ms | 1,190, 82, **28.0 ms** | 240, 114, 13.5 ms |
| 3 (no worker on that core) | 0, 9.9 ms | 2, 3, 10.2 ms | 3, 32, 10.1 ms |

So, under background load, the callback's ideal LP decides which worker it
pushes off, and how much: with the wrong LP, the median token went from 10 to
26 to 28 ms under light background load. In the 24-light cell with ideal LP 14,
972 of the 976 late starts on LP 14 came while the callback itself was running
on LP 14. With ideal LP 3, no late start was on the callback's own LP. On a
quiet PC the effect is small: the callback ran on LP 14 for only 13 of 8,400
layers. Each variant ran once, and the control (ideal LP 3) differs
in two ways: no worker on its core, and the main thread on it. This is also why
E15c's `host_func` varied so much between runs. The exact rule Windows uses to place the thread is not documented (the
ideal processor "does not guarantee that the ideal processor will be chosen
but provides a useful hint to the scheduler", Microsoft Learn). Seen here: ideal 14 lands on 14, 15 on 14, 11 on 8,
22 on 20. (E15c-trace, Result 6, for ideal 11 and 14: almost always an idle LP
if there is one; if not, the callback, boosted to priority 9, preempts a
lower-priority thread, though not always on its ideal LP.)

A third intervention, confining the callback thread to LPs none of our threads
use, gave 0 / 0 / 4 / 6 / 22 slow (quiet, 8 light, 24 light, 6 heavy,
12 heavy), none on a callback LP. That process's ideal LP happened to be 3,
already harmless, so this shows the confinement is safe, not that it helps.

**High priority also kept the driver's thread away (one run per cell).** The same cause
test with our workers at `THREAD_PRIORITY_HIGHEST`
(`final-b-high_priority_callback_ideal_*`, added after the results check
pointed out it had never been tried):

| Ideal LP set to | normal priority: slow (quiet / 24 light / 12 heavy), median at 24 light | highest: slow, median at 24 light | highest: layers the callback ran on LP 14 |
|---|---|---|---|
| 14 | 7 / 77 / 155, 26.3 ms | 0 / 0 / 7, 10.5 ms | 0 of 8,400 in each cell |
| 15 | 6 / 82 / 114, 28.0 ms | 0 / 0 / 4, 10.3 ms | 0 of 8,400 in each cell |

With our workers above it, Windows ran the callback thread somewhere else.
Each cell ran once.

Why a normal-priority thread can take the LP of a running normal-priority
thread at all: Windows raises a thread's priority for a short time when its
wait ends (Microsoft's "Priority Boosts" page: "When the wait conditions for a
blocked thread are satisfied, the scheduler boosts the priority of the
thread"; the page gives no size). That fits both tables, but the boost itself
was not measured. (E15c-trace, Result 6: the callback's wake-ups carry an
"Unwait" boost of +1, and it runs at 9.)

**NVML is not a cause.** Reading the GPU clock after every token, every 25th, or
never, under 12 heavy threads: `host_func` 146 and 181 slow, 160 and 137, 181
and 124; `mailbox_graph` 29 and 35, 30 and 41, 28 and 21.

### Result 2: LP 0. Cause: the GPU's interrupts and DPCs are taken on LP 0, about one per piece of completed work

Part A, a round trip pinned to one LP for 2 s, with LP 0's counters. The GPU's
clock fell during the run (2,490 to 615 MHz); LP 0 at 615 MHz took 26.6 us.

| Round trip on | trips/s | median | LP 0 interrupts/s | LP 0 DPCs/s |
|---|---|---|---|---|
| nothing (idle) | 0 | | 1,497 | 781 |
| LP 0 | 40,181 | 23.1 us | 40,937 | 41,250 |
| LP 1 | 148,956 | 5.6 us | 39,755 | 5,199 |
| LPs 2, 3, 4, 13 | 130,522 to 133,148 | 5.9 us | 45,713 to 47,272 | 4,730 to 4,999 |

- With the waiting thread on LP 0 there is one interrupt and one DPC on LP 0
  per round trip. The handler runs on the same LP as the thread that waits for
  the answer, so the thread sees the answer only after the handler is done.
- Part A2, what raises the interrupts (thread on LP 4): one operation completed
  at a time gives 1.03 interrupts per operation (a stream write, a copy, a
  released stream wait). Operations queued 64 at a time give 0.11 to 0.26 per
  operation. A query spin gives none.
- LP 0's interrupt rate tops out at about 41,000 to 58,000/s, one handler
  every 17 to 24 us. That is about the length of a round trip on LP 0.
- **The intervention (`lp0_poll`, final-h):** a kernel polls host memory for
  the CPU's value and answers in host memory, so no queue operation completes
  per trip. Round trip on LP 0: **2.0 us, the same as LPs 1, 2 and 4**, with
  LP 0 at its idle interrupt rate (277 to 1,555/s). The same probe's queue
  round trip: 22.5 us on LP 0, 4.0 us elsewhere.
- **Which thread runs for the GPU's work** (`who_wakes`, three runs): one
  thread in the System process, at priority 16, the same thread in all three
  runs. It accounts for nearly all the extra context switches on the PC:
  - 1.00 to 1.03 context switches per hand-over with one operation each;
  - 2.5 to 3.9 per hand-over of 64 kernels;
  - about one per copy (0.98 to 0.99) when copies alternate direction
    (Result 3);
  - but only 2.9k per second for 180k round trips per second, queued 64 at a
    time: single completions inside one piece of work do not wake it.

  So it runs about once per piece of work that Windows sends to the GPU. This
  test cannot tell whether it runs when the work is sent or when it completes.
  Its CPU time per wake is about 6 to 21 us (Windows samples it at the clock
  tick, so this is rough). Our process's other threads (the CUDA driver's) stay
  at 10 or fewer context switches per second. A System thread that runs per
  piece of work fits Windows' GPU scheduler, which runs on the CPU when HAGS is
  off. Its module cannot be named without the admin trace. (E15c-trace, Result 2:
  it starts in dxgmms2.sys, which holds Windows' GPU scheduler.)
- **Not explained: the second interrupt stream** (seen since Part A).
  Per-operation work also puts interrupts on one other LP, with no DPCs there,
  and that LP changes between runs (LP 1, LP 2, LP 10). One reading: these are
  the interrupts that wake the System thread on another LP. It fits only one
  kind of work: with one stream write per hand-over, LP 0 plus the busiest other
  LP comes to 0.83 to 1.04 times two interrupts per hand-over. It does not fit
  the others: a kernel per hand-over, alternating copies in one run, or the
  batched kinds, where LP 0 stays at 40,000 to 58,000/s whatever the rate. The
  probe never records where the thread runs. Test: the admin trace. (E15c-trace,
  Result 4: the counts fit the interrupts that wake idle LPs, per LP; this tally
  used one LP, and the thread spreads over two or more.)

**Not explained yet: why LP 0 was faster from idle.** `final-h-idle`, 200 ms
slices: from idle, LP 0 took 17.9 us while the GPU's clock was near 2,400 MHz,
then 23.4 to 23.7 us at about 600 to 900 MHz (power state P5). Warm, at
2,800 MHz, it took 22.5 us. Every other LP was faster warm. So LP 0's round trip
is not set by the GPU clock alone: it is fastest in a short window just after
idle. Test: the admin trace, which gives each interrupt handler's and DPC's
duration, in those slices. (E15c-trace, Result 1: the handler grows from 13
to 17 us 0.2 to 0.4 s before NVML reports P5; why, and the warm case, are still
open.)

### Result 3: the copy engines. What it is: the changes of GPU engine, each one a separate piece of work for a Windows thread on the CPU

Part C, GPU time per operation from events between operations (21 layers,
medians):

| Chain | per operation |
|---|---|
| kernel, kernel | 3.1, 3.1 us |
| copy to host, copy to host (one engine) | 5.0, 5.0 us |
| copy to GPU, copy to GPU (one engine) | 3.3, 3.3 us |
| kernel, copy to host, copy to GPU | 38.9, 35.8, 36.8 us |
| copy to host, copy to GPU | 42.3, 42.7 us |
| kernel, copy to host | 33.5, 30.1 us |
| kernel, then the same two hops by kernel through pinned memory (zero copy) | 4.1, 6.1, 7.2 us |

- Two operations on the same engine back to back cost 3 to 5 us each. Every
  **change of engine** (kernel to copy engine, or one copy engine to the
  other) costs 30 to 42 us.
- The events add engine changes of their own, so the same chains were also
  timed without them: kernel, copy to host, copy to GPU took 112.2 us per layer
  without events and 114.4 with them. The events do not create the cost.
- `who_wakes`: when copies alternate between the two directions, the System
  thread from Result 2 runs **once per copy** (0.98 to 0.99 context switches
  per operation; 63.7 to 64.5 per batch of 64). Copies in one direction: once per
  batch. So each change of engine is a separate piece of work that Windows
  handles on the CPU. Read: the GPU does not move from one engine to the next
  by itself; it waits for that CPU thread, and a wake-up plus a hand-over fits
  the 30 to 40 us seen on the GPU. Shown: the thread runs once per change.
  Not shown: that the GPU's wait is that thread's time (the admin trace would
  line the two up). (E15c-trace, Result 3: one change is a 35 us loop through the
  CPU, the same size.)
- **The CPU side** (`enqueue_cost`, final-j): queuing one operation costs
  0.5 us (stream write), 0.9 us (an 8 KiB copy) or 1.3 to 1.4 us (a kernel).
  Queuing a whole layer:

  | Layer | CPU to queue it |
  |---|---|
  | zero-copy mailbox layer | 5.2 us |
  | kernel, copy kernel, copy kernel | 4.1 us |
  | kernel, copy to host | 15.2 us |
  | kernel, copy to host, copy to GPU | 33.8 us |
  | copy-engine mailbox layer | 35.7 us |

  A layer costs 6.5 to 10 us more per change of engine than its calls do. A
  copy-engine token of 21 layers costs 749 us to queue. That matches the low
  end of E15c's 0.7 to 1.4 ms. The probe cannot tell whether the cost is the engine change
  itself or a hand-over the driver makes at each change.

### Result 4: `host_func`. What it is: about 35 us per layer before the CPU work starts, and a thread that lands where Windows puts it

Per-layer phase medians, quiet PC, 500 tokens (`final-b-quiet`, base):

| Mechanism | GPU done to CPU starts (`signal`) | CPU done to GPU resumes (`up`) | sum |
|---|---|---|---|
| mailbox in a graph | 3.7 us | 4.9 us | 8.6 us |
| mailbox | 3.3 us | 5.4 us | 8.7 us |
| `driver_sync` | 2.6 us | 35.1 us | 37.7 us |
| `host_func` | 34.9 us | 24.6 us | **59.5 us** |

- `host_func` pays about 35 us per layer before the CPU work can start. That
  fits the driver waking its callback thread; the probe does not separate the
  wake-up from other driver work in that span. In `driver_sync` the main thread is
  already spinning, so its `signal` is short. It pays instead in `up`: the
  launch calls and the driver's hand-over of the next layer.
- 21 layers × (59.5 − 37.7) us ≈ 0.46 ms per token, inside E15c's 0.34 to 1.2 ms.
- On top of that, the callback thread is the intruder of Result 1. It can also
  run on LP 0: 5,589 of 10,500 callbacks in one quiet cell (30 in another). LP 0 is busy
  with the GPU's interrupts (Result 2).

### Found on the way

- **The GPU's power state sets the round trip** (thread on LP 2). The SM clock
  does not.

  | Power state | Memory clock | PCIe link | Round trip | From |
  |---|---|---|---|---|
  | P2 | 10,251 MHz | gen 4 | 4.0 to 4.1 us (at SM 2,490 or 2,805 MHz alike) | final-e, after warm-up |
  | P3 | 5,001 MHz | gen 4 | 4.1 us | final-e, after 3.8 s of round trips |
  | P5 | 810 MHz | gen 2 | 5.6 to 5.9 us | final-h-idle, from idle (P5 from the first 200 ms) |
  | P8 | 405 MHz | gen 1 | 8.7 to 8.8 us | final-e, from idle (stayed in P8 for all 5 s) |

  Halving the memory clock at gen 4 (P3) changes it by 0.1 us (4.1 against 4.0). In P5 and P8 the
  memory clock and the link generation fall together, so this cannot tell
  which one matters. E15c's "4.0 warm, 5.8 from idle" matches P2 and P5. Not
  explained: from idle, the GPU stayed in P8 for 5 s of round trips in one
  probe, and was in P5 within 200 ms in the other (whose LP 0 run from idle
  even started in P2).
- **In one CUDA context, work in a second stream waited for the first stream**
  (`concur_check`, on the GPU's clock). This is an observation, not an
  explanation. It held in 36 of 36 same-context cases
  (3 reps × 6 cases × 2 stream priorities):
  - stream 1 holds a stream wait for 100 ms: stream 2's stamp runs at
    100.0 ms;
  - stream 1 runs a 50 ms one-block kernel: stream 2's one-block kernel runs at
    50.0 ms, whether it is handed over 5 ms later or together with stream 1's
    work;
  - the same with a kernel that only reads the GPU's clock and touches no
    memory;
  - the same at the highest stream priority, and with eager module loading
    (`final-i-eager`, to rule out lazy loading).

  The device reports `concurrent_kernels = 1` and 5 async engines, on WDDM.
  Only tiny stream-2 kernels and stamps were tested. "HAGS off" is the registry
  setting (`HwSchMode` 1), not a reading of what the driver does. This PC
  cannot tell WDDM apart from this driver version. Nothing in the probe
  serialises the streams: both are non-blocking, there is no default stream,
  and the flush order is as described (checked in fix check 3).
  Work from a second context got the GPU after 25.5 to 40.7 ms, a time slice
  (or, in 3 of 36 rows, ran before stream 1 had started).
  Part F agrees: a stream-2 operation waits for the whole of stream 1's held
  wait (155 to 207 ms mean), or for each of stream 1's big kernels
  (189 to 201 us). The research note
  `docs/research/R-diag-wddm-stream-concurrency.md` found NVIDIA forum replies
  saying WDDM makes concurrency hard to get, and no documentation of this
  exact behaviour. Not tested: copy-engine copies in stream 2 beside a kernel,
  and HAGS on.
- **Other programs' GPU work waits while the mailbox waits** (Part G). A second
  context draws a frame every 16.7 ms. Our mailbox tokens made its frames take
  4.3 ms mean and 9.3 ms max (one 64 MiB read per frame), against 0.38 and
  0.54 ms with `driver_sync` and 0.20 and 0.30 ms with our side idle. The other
  context gets in when our queue empties, or after a time slice. Our tokens
  were not slowed (0 or 1 slow of 300).
- **The polling kernel blocks everything else too** (final-h, `other_work`).
  While it runs, a tiny kernel on another stream of the same context waited up
  to 300 ms, the kernel's whole run. A second context's frames took 29.6 ms
  mean and 63.5 ms max. So it is a test tool, not an engine design.

### What it means for the engine (Alexandria P01, C1 and C3)

1. **Never change GPU engine per layer.** Each change costs 30 to 42 us of GPU
   time and 6.5 to 10 us of CPU to queue, and runs a Windows thread. Keep the hidden
   state on zero copy (kernels through pinned memory), as E15c said; now with
   the cause.
2. **Run the engine's CPU workers above normal priority**
   (`THREAD_PRIORITY_HIGHEST` here). It removed nearly every slow token under
   background load, and kept the driver's callback thread off the workers' LPs
   even when that thread was placed on one. Cost to other programs: none seen
   up to the load tested.
3. **Do not let a driver thread run on a worker's LP.** Better: no per-layer
   driver callback at all (the mailbox has none). If `host_func` is used, set
   the callback thread's ideal LP, or its affinity, from inside its first
   callback.
4. **Keep the waiting thread off LP 0**, as E15c said. Now the cause is known:
   LP 0 runs the GPU's interrupt handlers.
5. **Do not count on a second stream for overlap.** On this PC a second stream
   in the same context did not run beside the first: kernels and stream
   operations waited, even a kernel that touches no memory. A prefetch is a
   copy, and copies in a second stream were not tested (E15d), nor HAGS on.
   Until then, plan overlap from the order of one queue.
6. **The mailbox holds the GPU for other programs**: frames up to about one
   token late here. With real tokens near or over 30 ms, the delay would be
   about one time slice (untested).
7. **Warm the GPU before the first token**: from idle, a round trip costs about
   twice as much (P8: 8.7 us against 4.0).

### Still open, and the test for each

| Open | Test |
|---|---|
| Why LP 0's round trip is 17.9 us just after idle and 22.5 to 23.7 us later | **Partly answered in E15c-trace** (Result 1): from idle, the GPU interrupt's handler grows from 13 to 17 us, 0.2 to 0.4 s before NVML reports P5. Why it grows, and the warm case (handler 12 us, 10.3 us unexplained), stay open there |
| The exact rule that places the callback thread (15 to 14, 11 to 8, 22 to 20) | **Partly answered in E15c-trace** (Result 6; ideal 11 and 14 traced, 15 and 22 not): almost always an idle LP if there is one; if not, the callback (boosted to priority 9) preempts a lower-priority thread, on 14 when 14 is the ideal, but with ideal 11 on LP 8 or 9 even when LP 11's thread was lower. Which LP it picks stays open |
| The second interrupt stream on one other LP (fits "wake-up interrupts" for one kind of work only) | **Answered by a fit of counts in E15c-trace** (Result 4): per LP, the counts fit the interrupts that wake idle LPs (in the busy kinds other than round trips mostly to run the GPU scheduler's thread); the wake-up interrupt itself is not seen |
| Whether the GPU's 30 to 42 us per engine change is the System thread's time | **Fits in size, in E15c-trace** (Result 3): a 35 us loop through the CPU per change (handler 15 us; handler end to the thread woken in the DPC, 3; wake-up 4; the thread's run 9; about 4 left for the copy and the interrupt's delivery). E15c-diag's 42.3 and 42.7 us are 7 us more; measured in different runs |
| The name of the System thread that runs per hand-over | **Answered in E15c-trace** (Result 2): it starts in dxgmms2.sys, which holds Windows' GPU scheduler (the routine is not named) |
| Whether HAGS on lets a second stream run beside the first, and changes the engine-switch cost | E15c-hags: the same probes with HAGS on (restart, owner's call) |
| Copy-engine copies in a second stream beside a kernel | E15d |
| Why the GPU from idle stayed in P8 for 5 s in one probe and was in P5 within 200 ms in another; P5's memory clock against its link speed | A probe that sets the power state's cause apart (warm-up kind and length) |
| The cost to other programs of high-priority workers when the PC is full | A load that uses every LP |

### Limits

- One PC, one driver, Windows only, HAGS off. Nothing here says anything about
  Linux.
- A simulation: no model, made-up work, GPU and CPU in turns.
- Off-CPU time is "not running", not "pushed off by another thread". It also
  counts interrupt and DPC time on that LP, if Windows charges it to the thread
  (not documented). The probe's own calls add about 0.5 to 1 us per span.
- The probe's timing calls sit inside the timed phases: every phase is a few us
  high, by the same amount in every cell. Compare cells; do not quote a phase as
  the mechanism's bare cost.
- The 1.5 × median rule for "slow" and the per-phase medians pool all layers. In
  `driver_sync`, `up` includes the next layer's launch calls (a new detector
  covers the main thread there).
- `sm_mhz` per token is the last GPU-clock reading, up to 24 tokens old. Our
  background GPU load is pinned to LP 23, the other half of a worker's core.
- The confinement LPs are the other halves of our workers' cores. Background
  threads can run there too.
- `enqueue_cost` times whole layers, not single calls. `concur_check`'s
  "flush stream 1 only" cases cannot tell "not handed over" from "handed over
  but queued behind stream 1".
- `who_wakes` sees context switches and CPU time, not where a thread ran or
  why. Thread names come only from Windows' own processes.
- Each final cell ran once (400 or 500 tokens). Some conclusions rest on
  repeated process runs: the callback's placement was recorded in every
  `host_func` run, `who_wakes` ran 3 times, `concur_check` 3 times (plus the
  eager-loading run).

### Mistakes caught on the way

- The first frame timer for Part G slept with `sleep_for(200 us)`. On Windows
  that sleeps a whole 15.6 ms tick, so every frame looked 15.7 ms late,
  including the control. Caught by the control; fixed (spin and a
  high-resolution timer) and rerun.
- A dose test for LP 0 could not work: the round trips themselves already held
  LP 0 at its interrupt ceiling. Dropped; it led to Part F.
- Version bumps made by an unchecked text replace failed silently twice
  (`lp0-poll-1`, `enqueue-cost-1` printed after the code changed). Every bump is
  now asserted.
- One probe was edited and run without a rebuild. That whole batch was rerun.
- `who-wakes-1` read per-thread rates from Windows' performance counters. Their
  thread names ("svchost#k/index") are renumbered while a window runs, so
  Windows subtracted one thread's count from another's: one "thread" used 1,426%
  CPU. I caught it when reading the output; the third check had passed that
  code. `who-wakes-2` reads the process list itself.
- `concur_check` called a second-context stamp that ran 0.1 ms before stream 1
  started "ran at once". It now says "ran before stream 1 started".
- The first draft of this entry put 0 under "late starts on LP 14" for ideal
  LP 3; that was the count on the callback's own LP (the files say 2 and 3).
  The results check caught it.

### What the review changed

Four fresh checks (Claude Sonnet), each on the code as it then stood:

- **Code review** of e15c-diag-10: 4 wrong, 14 misleading. Fixed:
  - a 2 s wait in the worker pool (now 300 ms);
  - the GPU clock line measured once per cell (now before and after, with drift
    reported);
  - the background GPU program had no ready handshake;
  - the cause labels named the wrong thread;
  - NVML after every token (now every 25th, and tested);
  - a hole in the late-start detector (the worker's off-CPU time before its job
    was not covered);
  - ten smaller items.
- **Fix check 1**: 2 wrong.
  - The polling kernel ignored "stop" when its answer was already there, so a
    failed run could leave it on the GPU until its 400 ms limit; now checked
    before every trip.
  - The "together" case in `concur_check` handed stream 2 over alone; now both
    streams are flushed back to back.

  Also: one rare event split over two phases could be labelled "spread". Now
  each layer's whole excess is used.
- **Fix check 2**: no wrong items. 7 misleading, all now in Limits above, and a
  table script that left out two phases.
- **Results check** of this entry (`docs/reviews/E15c-diag-results-check.md`):
  2 wrong, both fixed. The ideal-LP-3 row had 0 where the files say 2 and 3,
  and the notes named a program on the PC. 9 misleading, all taken: three
  "Cause:" headings softened to what was shown, the power-state table split
  by source with its open question, the stream advice hedged, ranges
  corrected. Its point that high priority had never been tried against a
  misplaced callback became a new test (Result 1).
- **Results check 2** (`docs/reviews/E15c-diag-results-check-2.md`), on the
  fixed text and the new high-priority test: no wrong items, no privacy leak;
  the new table matches the files. 2 misleading (both in Alexandria's wording)
  and 5 minor, all taken.
- **Fix check 3** (`who-wakes-2`, `concur-check-4`, the ideal-LP test): no
  wrong items; no privacy leak; the process-list layout matches the public
  definitions. 5 misleading, all taken: "once per hand-over" became "once per
  piece of work sent to the GPU"; the second interrupt stream went back to
  "not explained"; CPU per wake widened to 6 to 21 us; the stream result is
  stated as an observation; the ideal-LP test's limits are given
  (`docs/reviews/E15c-diag-fix-check-3.md`).

## E15c-trace: what a kernel trace shows (HAGS off)

### Question

E15c-diag left five rows that only a kernel trace could settle: why LP 0 is
faster just after idle; the rule that places the CUDA driver's callback thread;
the second interrupt stream on one other LP; whether the GPU's 30 to 42 us per
engine change is the System thread's time; and that thread's name.

### Words used here

- **LP**: logical processor. This CPU has 24, two per core; the two LPs of one
  core (0 and 1, 14 and 15, ...) are **SMT siblings**. The trace calls them CPUs:
  CPU 0 is LP 0.
- **Interrupt handler**: code a CPU runs at once when a device (here the GPU)
  signals it, ahead of everything else on that CPU. **DPC** (deferred procedure
  call): follow-up work the handler queues; it runs on the same CPU right after,
  still ahead of every thread. **Vector 129** is the number the GPU's
  interrupts used.
- **Priority**: Windows runs the highest-priority ready thread first (0 to 31;
  ordinary threads run at 8). A thread **preempts** another when it takes that
  thread's LP because its priority is higher. A thread is **readied** (woken)
  when its wait ends. The **wait boost**: Windows raises a thread's priority for
  a short time when its wait ends. The **ideal LP**: the LP Windows prefers for a
  thread, a hint and not a rule. The trace marks a wake-up whose wait ended with
  the reason **"Unwait"** and the size of the boost it got.
- **Inter-processor interrupt**: an interrupt one LP sends another, for example
  to make an idle LP run a thread.
- **P2, P3, P5, P8**: the GPU's power states (P2 is its working state here; the
  higher numbers are lower clocks). **NVML** is NVIDIA's monitoring library; the
  probes ask it for the state every 200 ms.
- **p10 / p90**: the 10th and 90th percentiles.

### How

- The owner ran `tools/admin_trace.ps1` from an elevated PowerShell on
  2026-12-11, 21:38 to 21:40, with hardware GPU scheduling (HAGS) still off. It
  is an xperf kernel trace: process and thread events, image loads, interrupts,
  DPCs, context switches, ready-thread events, inter-processor interrupts and
  idle states. No stacks. 98.4 s, no events lost.
- Four probes ran inside it: `lp0_poll --idle-trace`; `who_wakes`; `e15c_diag`
  base (`host_func` and the mailbox in a CUDA graph, 12 heavy background threads,
  200 tokens); and `e15c_diag` with the callback thread's ideal LP set to 14
  (`host_func`, 24 light background threads, 200 tokens).
- The trace names every process on the PC, so it stays outside the repository.
  The scripts that read it are in `tools/admin_trace/`; their output, the four
  probes' own output and the time windows used are in `results/E15c-trace/`
  (`NOTES.md`). The scripts print only Windows' own process names, our probes'
  names, and "other".
- Two facts about xperf's text dump were tested before any number was taken
  from it (`fmt_tests.py`, `out-fmt-tests.txt`, on the `host_func` ideal-14
  run's window):
  1. **Interrupt and DPC timestamps mark the end of the handler.** A DPC cannot
     start while an interrupt handler runs on its CPU. Read as start times,
     58,486 of 99,732 DPCs would start inside a handler on their CPU (57,797 by
     more than 1 us); read as end times, none start more than 1 us before the
     handler's end (1,385 start 1 us before it, which with timestamps in whole
     microseconds is a DPC starting as the handler ends).
  2. **A context switch's `IdealProc` is the ideal LP of the thread switched
     out**, not the one switched in. As the thread switched out, each thread keeps
     one value: the worker pinned to LP 14 shows 14 in 1,826 of its 1,828
     switches out, the callback thread 14 in 5,441 of 5,443 (the other values
     come from before each was moved), and 161 of the 178 threads with at least
     100 switches show a single value. As the thread switched in, none of the
     threads does.

### Result 1: LP 0. Each round trip brings one GPU interrupt, and its handler is most of the trip from idle

`lp0_poll`, round trips through the GPU queue, from the trace (medians;
`out-lp0-trip.txt`). With the probe on LP 0, each trip is one interrupt. The
times between interrupts are skewed: from the rates, the mean is longer (20.4,
26.8 and 25.8 us for the three rows), and the probe's own trips per second
agree with the rates.

| Phase (from the phase's start) | GPU interrupts on CPU 0 per s | one trip (time between interrupts) | handler | DPCs per trip (their time) | the rest |
|---|---|---|---|---|---|
| from idle, 0 to 0.8 s | 49,082 | 17 us | 13 us | 1.03 (0.5 us) | 3.5 us |
| from idle, 1.0 to 2.9 s | 37,286 | 22 us | 17 us | 1.03 (0.7 us) | 4.3 us |
| warm | 38,800 | 23 us | 12 us | 1.03 (0.7 us) | 10.3 us |

With the probe on LP 2 it makes about 170,000 trips per second, so the
interrupts are not one per trip:

| Phase (from the phase's start) | GPU interrupts on CPU 0 per s | time between interrupts | handler | DPCs per interrupt |
|---|---|---|---|---|
| from idle, 0 to 1.8 s | 45,818 | 16 us | 15 us | 0.15 |
| from idle, 1.95 to 2.85 s | 42,933 | 19 us | 19 us | 0.13 |
| warm | 47,985 | 16 us | 15 us | 0.14 |

- With the probe on LP 0, each trip brings one GPU interrupt to CPU 0 (vector
  129, handled by dxgkrnl.sys; the trace's interrupt rate and the probe's trip
  rate agree within about 1 %), and the probe waits through the whole handler.
  **The handler is two thirds to three quarters of the trip from idle (13 of 17
  us by median, of 20.4 by mean) and about half when warm (12 of 23 us).**
- **The change about a second after idle is the handler getting longer**, 13 to
  17 us. The number of interrupts per trip does not change. The change came
  about 0.9 s into the phase in this trace (1.0 s by the probe's own 200 ms
  readings), and at 1.4 s (`h-3`) and 1.6 s (`final-h-idle`) in two untraced
  runs. Each time it came 0.2 to 0.4 s (one or two of the probe's readings)
  before NVML first reported P5; at the change itself NVML still reported P2. With the probe on LP 2 (one run), the
  handler went from 15 to 19 us in the same reading where that probe's own
  round trip went from 4.1 to 5.6 us; NVML reported P3 from 0.4 s before it and
  P5 0.2 s after it. Read, not shown: the GPU's move to a lower power state
  starts before NVML reports it, and the handler, which reads the GPU's
  registers across PCIe, is slower there.
- The trace's DPC routines on CPU 0 look the same before and after the change
  at 100 ms resolution (`out-lp0-bins.txt` lists the two busiest per bin). A
  finer look (50 ms bins) found the same, but that output was not kept; and
  Windows Task Manager, which probably reads the GPU's state, was open during
  the trace and during both untraced runs.
- **When the GPU finishes work quickly, CPU 0 is mostly busy with this
  handler.** With the probe on LP 2, CPU 0 handled 43,000 to 48,000 GPU
  interrupts per second, 69 to 82 % of its time.
- With the probe on LP 0, the trace's rates give CPU 0 about 66 % of its time
  in the handler and DPCs in the first phase (49,082 per s x 13.5 us), which
  agrees with the probe's own counter (62 to 70 % in three of its readings; the
  fourth, at the phase's edge, 55 %).
- **Not explained: the warm phase on LP 0.** Its handler is the shortest
  (12 us), yet each trip has 10.3 us outside the handler and DPCs, against 3.5
  to 4.3 us from idle. On LP 2, warm and from-idle trips are the same (4.0 and
  4.1 us).

### Result 2: the System thread starts in dxgmms2.sys, and runs when work is sent

The System thread at priority 16 from E15c-diag (thread 1660 in this trace)
starts in **dxgmms2.sys** (`rundown.py`, `out-rundown.txt`: thread 1660,
process System, base priority 16).
dxgmms2.sys holds the part of Windows that schedules work onto the GPU when
HAGS is off, and its video memory manager; without symbols the routine is not
named. Who wakes the thread, per second, during `who_wakes` (windows 1.8 to
2.0 s long, read off the 200 ms bins; `out-readiers.txt`):

| Kind of work (rate sent) | woken by our sending thread | woken from the GPU interrupt's DPC | other |
|---|---|---|---|
| round trips (2,703 per s) | 2,691 | 131 | 196 |
| a stream write each time (33,552 per s) | 32,346 | 846 | 138 |
| a kernel each time (34,575 per s) | 33,704 | 847 | 149 |
| batches of 64 kernels (5,853 per s) | 17,464 | 2,114 | 146 |
| batches of 64 copies, one direction (5,487 per s) | 5,457 | 110 | 215 |
| batches of 64 copies, alternating directions (413 per s; 26,830 copies per s) | 958 | 24,312 | 156 |
| a polling kernel (no work sent) | 3 | 203 | 224 |

So it runs **when work is sent**: our thread wakes it about once per
submission, and about 3 times per batch of 64 kernels (not explained). When
copies inside one batch alternate between the two copy engines, the GPU
interrupt's DPC wakes it about once per copy (0.91 per copy). Read, not shown
(the trace has no stacks): it is woken to send the next copy to the other
engine.

### Result 3: one change of copy engine is a loop through the CPU, 35 us

The alternating copies, followed one copy at a time (`chain.py`,
`out-chain.txt`; 46,025 copies, medians; the script drops the few gaps over
200 us between interrupts):

| Step | time |
|---|---|
| a GPU interrupt's handler on CPU 0 ends; the scheduler thread is woken in the DPC | 3 us |
| woken to running (its LP was usually idle) | 4 us |
| the scheduler thread runs | 9 us |
| its end to the next handler's end | 19 us, of which the handler itself 15 us |
| **one copy to the next (handler end to handler end)** | **35 us** (p10 34, p90 45) |

About 4 us are left between the thread's end and the next handler's start: the
most the copy itself and the interrupt's delivery can take (a remainder of
medians, using the earlier handler's length; not a GPU measurement). This
matches in size, not exactly, the 30 to 42 us per engine change that E15c-diag
Part C measured on the GPU's clock (copy to host then copy to GPU: 42.3 and
42.7 us, 7 us more than this loop's median; the two were measured in different
runs).
Almost all of it is CPU time: the interrupt, the DPC, waking the scheduler
thread, and its run.

### Result 4: the second interrupt stream fits idle LPs being woken

On each LP other than 0, `who_wakes`' interrupt count is close to the trace's
wake-ups from idle on that LP plus its device interrupts (`ww_table.py`,
`out-ww-table.txt`, which gives the two LPs with the most such interrupts per
kind; the busiest is shown here):

| Kind | LP | `who_wakes` interrupts per s | trace: wake-ups from idle per s | of them, the scheduler thread | trace: device interrupts per s |
|---|---|---|---|---|---|
| a stream write each time | 11 | 18,252 | 17,426 | 16,870 | 20 |
| a kernel each time | 6 | 15,470 | 15,084 | 14,239 | 15 |
| batches of 64 kernels | 10 | 17,852 | 18,076 | 17,601 | 7 |
| alternating copies | 6 | 23,161 | 21,136 | 20,458 | 820 |
| a polling kernel | 7 | 2,221 | 1,499 | 0 | 708 |
| idle | 7 | 1,367 | 1,298 | 238 | 14 |

- Over all 22 rows of `out-ww-table.txt`, wake-ups plus device interrupts come
  to 73 % to 109 % of `who_wakes`' count, 17 rows within 90 to 104 %
  (`ww_fit.py`, `out-ww-fit.txt`).
- In the busy kinds (a stream write or a kernel each time, the batches, the
  copies), the GPU scheduler thread makes up 73 to 99 % of these wake-ups, above
  92 % in 10 of the 14 rows; in the round trips, 35 and 62 %. In the idle and
  polling-kernel rows it is 0 to 18 %, and the counts fit there as well.
- So the second stream fits the interrupt that wakes an idle LP to run a thread,
  whichever thread it is; in the busy kinds that thread is mostly the GPU
  scheduler thread. It is a fit of counts: the trace's inter-processor interrupt
  events record only one kind, so the wake-up interrupt itself is not seen.
- E15c-diag (Result 2) found that this stream "does not fit" several kinds. It
  compared against one LP only; the thread spreads over two or more LPs, and per
  LP the counts fit.

### Result 5: `host_func`. Two thread wake-ups after the interrupt

The callback thread is not woken by the DPC. The DPC wakes another thread of our
process (presumably the CUDA driver's), which then wakes the callback
(`hf_chain.py`, `out-hf-chain.txt`). In the ideal-14 run that thread woke the
callback 4,620 times, and 4,475 of those times it had itself just been woken by
the DPC on CPU 0; in the base run, 4,620 and 4,453. Chains with over 500 us
between the two wake-ups are dropped.

| Step (medians) | ideal LP 14 run | base run |
|---|---|---|
| the interrupt handler that starts it | 18 us | 18 us |
| handler end to the driver thread woken | 3 us | 4 us |
| woken to running | 6 us | 7 us |
| its run to the callback woken | 4 us | 4 us |
| woken to running | 6 us | 7 us |
| handler end to the callback running | 19 us (p90 27) | 22 us (p90 28) |
| **handler start to the callback running** | **38 us** (p10 33, p90 49) | **41 us** (p10 35, p90 50) |

E15c-diag measured about 35 us per layer before the CPU work starts, on a quiet
PC and without a trace. These two runs had background load and the trace's own
cost, so the two agree in size, not to the microsecond. The handler that
starts each chain (18 us) is longer than the round-trip probe's in P2 (12 to
15 us; 17 to 19 us as the GPU leaves P2),
and in the ideal-14 run longer than the median of all GPU interrupt handlers on
CPU 0 in the same window (15 us, p90 31; base run 18 us, p90 33). Not
explained.

### Result 6: where Windows runs the callback thread. An idle LP first; if none, it preempts a lower-priority thread

`cb_place.py`, `out-cb-place.txt`, 4,624 callback wake-ups in each run's
window. "Our workers" are the ten threads of our process that ran on one even
LP (4 to 22) in at least 95 % of their switches: the pinned workers; the
background-load threads move between LPs and are counted apart.

- **The callback runs at 9 after a wait boost.** 4,620 of its 4,624 ready
  events in each run carry Windows' "Unwait" boost of +1, and it ran at
  priority 9 in 1,051 of its 1,058 preemptions (base run) and 666 of 668
  (ideal-14 run). Our pinned workers run at 8.
- **If an LP is idle when the callback is woken, it almost always runs on an
  idle LP**: 3,542 of the 3,605 base-run wake-ups with an LP idle at that
  moment (98 %), and 3,919 of 3,940 in the ideal-14 run (99.5 %). In all, 77 %
  of wake-ups (base run, 12 heavy background threads) and 85 % (ideal-14 run,
  24 light) landed on an idle LP.
- **If no LP is idle, it preempts a thread of lower priority**: 996 of the
  1,058 preemptions in the base run and 653 of 668 in the ideal-14 run came
  with no LP idle. The threads pushed off ran at priority 8 or lower.
- With its ideal LP at 14 (a worker's LP), those preemptions land on LP 14 and
  push the pinned worker there off: 620 of 4,624 wake-ups (606 with no LP idle).
- In the base run Windows had given it ideal LP 11, an LP none of our workers
  use. With no LP idle:
  - when LP 11's thread had priority 6 or 7, the callback took LP 11 (152);
  - when LP 11's thread had priority 8 (still below the callback's 9), the
    callback did **not** take LP 11: it went to LP 8 (494 times) or to LP 9
    (289). On LP 8 it pushed off the worker pinned there, at 8 (521 of the 522
    preemptions there with no LP idle); on LP 9, threads at priority 0 to 8.
  So it is not simply "the ideal LP if its thread is lower". Which LP Windows
  picks among several running lower-priority threads is not settled.

Read, not shown by the trace: the late worker starts of E15c-diag come from
this, because with every LP busy the boosted callback (9) outranks a worker
(8); workers at `THREAD_PRIORITY_HIGHEST` (10) are above it, which fits that
fix working in E15c-diag (0 of 8,400 layers on LP 14). The trace has no worker
late starts in it to check this against.

### What it means for the engine (Alexandria P01, C1)

The rules from E15c-diag stand with HAGS off; the trace gives their causes.
With HAGS on, several change (E15c-hags).

1. **Keep latency-critical threads off LP 0.** With HAGS off, each GPU
   completion that raises an interrupt costs LP 0 a 12 to 19 us handler.
2. **Send work in batches.** Each submission wakes the GPU scheduler thread
   about once (a batch of 64 kernels about three times), on some other LP.
3. **Do not change copy engines inside a hand-over.** Each change is a 35 us
   loop through the CPU. Moving the data by kernel through pinned memory (the
   zero-copy path) avoids it.
4. **`host_func` costs an interrupt and two thread wake-ups per layer**, about
   35 to 41 us.
5. **Run the workers above priority 9** (`THREAD_PRIORITY_HIGHEST`). The
   callback thread is boosted to 9 when its wait ends, and when every LP is busy
   it pushes off whatever runs at 8.

### Still open, and the test for each

| Open | Test |
|---|---|
| LP 0 warm: 10.3 us per trip outside the handler | Times inside each trip from the probe itself (when it writes, when it sees the flag, gaps in its polling loop where an interrupt took the LP); no admin rights needed |
| Why the handler is slower 0.2 to 0.4 s before NVML reports P5 | The same handler times with the GPU's clocks or link speed held fixed (needs administrator rights, owner's call) |
| Which LP Windows picks for the callback among several running lower-priority threads (base run: LP 8 or 9, not ideal LP 11) | A trace with the ideal LP set on a core where every LP runs the same priority |
| Batches of 64 kernels wake the scheduler thread about 3 times per batch | A trace with stacks on the submitting thread |
| The handler that starts each `host_func` chain is longer (18 us) than the median GPU handler in the same window (15 us, ideal-14 run) | A trace with stacks |

### Limits

- One trace, one run per probe, HAGS off.
- The windows inside `who_wakes` and `lp0_poll` were read off 100 to 200 ms
  bins, by the order the probes run their phases; they are 0.2 s narrower than
  the probes' own windows.
- No symbols and no stacks: the modules are named, the routines are not.
- An LP counted as idle may have a busy SMT sibling; the scripts do not look at
  siblings. "Idle at the ready event" can be 5 to 7 us stale by the time the
  thread runs, and in the first moments of each window the scripts do not yet
  know every LP's state.
- **Windows Task Manager was open** during the trace and during two E15c-diag
  runs (`h-3` and `final-h-idle`). Its refresh wakes a kernel worker thread
  about once a second, and it probably reads the GPU's state. E15c-hags ran
  without it (checked before its runs: `results/E15c-hags/NOTES.md`).
- The trace adds work for every event it records. The probes stayed within
  about 1 us of untraced runs: LP 0 from idle 16.9 us traced against 17.9 to
  18.1 untraced (faster under the trace; not explained), LP 0 warm 22.7 against
  22.5. LP 2 from idle cannot be compared: the untraced runs started from P8 or
  P5.

## E15c-hags: the same probes with hardware GPU scheduling on

### Question

Windows can let the GPU schedule its own work ("hardware-accelerated GPU
scheduling", HAGS). E15c-diag ran with it off. What changes when it is on: the
costs of waits and signals through the GPU's queue, LP 0's load, other work
beside ours, and the token times?

### How

- The owner turned HAGS on in Windows' settings (`HwSchMode` 2) and restarted
  the PC on 2026-12-11 at 22:56. Same driver (610.88), Windows build and power
  plan as E15c-diag. Checked before the batch and again before `wait_anatomy`:
  Task Manager not running; Ollama (not ours) running with no model loaded; the
  status bar stopped.
- E15c-diag's final pass and cause tests ran again, 23:10 to 23:25: `e15c_diag`
  at version 14 (E15c-diag's own runs were versions 12 to 14, which differ in
  added variants and analysis fixes only), the other probes at their E15c-diag
  versions except `who_wakes` (version 3 here, 2 in E15c-diag),
  with the same file names (`results/E15c-hags/runs.sh`), so the same tools read
  both: `python tools/hags_compare.py` prints them side by side
  (`out-compare.txt`).
- A new probe, `bench/wait_anatomy.cpp`, then took one queue operation apart
  (three runs, 23:44 to 23:45; `out-wait-anatomy.txt`):
  - **W1**: the CPU writes a value D us after it saw the GPU's last answer; the
    GPU waits for that value, then writes a flag. Delays 0 to 1,000 us, in a
    random order, the GPU's clocks warmed before each.
  - **W2**: 64 operations queued that never block (writes; waits already
    satisfied, each followed by a write; 64 satisfied waits then one write).
  - **W3**: trains of 8 (or 64) operations in one submission. A watcher thread
    on another LP notes when each one shows up in host memory.
  - **REF**: a kernel that polls host memory, for comparison.
  - It reads LP 0's interrupts and DPCs per operation from Windows' counters.
- HAGS off is E15c-diag, run on the previous boot, about 2 to 3 hours earlier.
  `wait_anatomy` has no HAGS-off run.

### Words used here

The E15c-trace entry explains LP, interrupt, DPC, priority and ideal LP. Also:

- **System thread**: a thread of Windows' own kernel (process "System"), here
  one of the graphics kernel's worker threads.
- **Pinned memory**: host RAM the GPU can read and write directly.
- **Enqueue call, submission, flush**: each CUDA call that queues work is an
  enqueue call; the driver hands queued work to the GPU in submissions; the
  probes force a submission with a stream query, called the flush here.
- **Queue operation**: a stream wait (the GPU waits until a value in pinned
  memory changes) or a stream write (the GPU writes a value there), queued
  between kernels.
- **CUDA graph**: a recorded sequence of GPU work started by one call.
- **Zero copy / copy engines**: moving the hidden state by a kernel that reads
  or writes pinned memory, or by the GPU's separate copy units.
- **Driver sync, `host_func`, mailbox**: E15c's hand-offs. The CPU waits for the
  GPU in the driver; the GPU calls a CPU function; the GPU signals and waits
  through pinned memory (queue operations).
- **P2, P5, P8**: the GPU's power states, P2 the fastest seen here. **SM
  clock**: the GPU cores' clock, read through NVML, NVIDIA's monitoring library.
- **Slow token**: a simulated token longer than 1.5 times the cell's median.

### Result 1: a wait or write through the GPU's queue costs 17 to 26 us when it follows other work

| Round trip through the queue (the GPU waits for a value, then writes a flag) | HAGS off | HAGS on |
|---|---|---|
| LP 2, GPU warm (H) | 4.0 us | 53.4 to 65.4 us |
| LP 2 from idle, GPU in P8 (E) | 8.7 to 8.8 us | 74.0 to 93.1 us |
| LP 0, GPU warm (H) | 22.5 us | 53.7 to 54.3 us |
| LP 0 interrupts per trip, LP 2 (H-idle) | 0.30 to 0.37 | 2.02 to 2.73 (two runs) |

`wait_anatomy` with HAGS on:

Ranges below are over the three runs (each run's median per step).

- **The first operation on an idle stream is fast; the ones after it are
  not.** A train of stream writes: the first shows in host memory 5.6 us after
  the first enqueue call starts, the second 18 to 20 us after it, each next one
  23.9 to 26.3 us after the one before.
- **It is the queue operation that is slow, not the work before it.** Tiny
  kernels in a row show 4.1 to 4.5 us apart, the time of one launch call. Kernel
  and write alternating: a write shows 16.9 to 23.3 us after the kernel before
  it, a kernel 2.5 us after the write before it.
- **A satisfied wait costs about as much as a write.** 64 satisfied waits then
  one write: 20.6 to 22.0 us per wait; a satisfied wait then a write: 43.1 to
  43.6 us per pair (W2, from the flush), 48.3 to 50.3 us per pair in a train (all
  steps).
- **A blocked wait followed by a write.** W1: 49.5 to 52.7 us at D = 0, falling
  about one for one with D to 25.9 to 36.6 us at D = 25; from there it stays at
  25 to 43 us (most readings 27 to 35) up to D = 500, and 34.8 to 37.9 us at
  1,000. No sawtooth, so the GPU does not re-check on a timer. H's 53 to 65 us round
  trip (also 64 pairs per submission) is close to the D = 0 case. Reading: the blocked wait sees the value within a few
  us, and the write after it costs the rest. A wait followed by a kernel, the
  mailbox's case, was not tested.
- **Each stream write or wait costs LP 0 about one interrupt and two DPCs**
  (stream writes: 1.10 to 1.15 interrupts and 1.76 to 1.78 DPCs per write;
  tiny kernels: 0.34 to 0.37 and 0.17 to 0.24).
- **Two System threads run for it** (`who_wakes`, three runs), where E15c-diag
  saw one (thread 1660): threads 1584 (priority 8) and 1592 (priority 16). Per
  round trip (a wait and a write), each runs 1.6 to 2.0 times (once 1.0). Per
  submission of a kernel then a write, about once each (0.97 to 1.0). Per write
  alone in its submission, which is fast, 0.12 to 0.18. Per batch of 64
  kernels, 4.0 to 5.3.
- **LP 0's sleep is not the cause.** With LP 0 kept busy by a spinning thread,
  writes show 24.4 to 26.6 us apart from the third on, the same.
- **A kernel that polls host memory takes 2.0 us per round trip** in all three
  runs, with no interrupts, as with HAGS off.

Reading, not shown: before each such operation the GPU stops until the CPU has
handled an interrupt and run the System threads, like the copy-engine change with
HAGS off (E15c-trace, Result 3). Test: a kernel trace with HAGS on
(`tools/admin_trace_hags.ps1`, owner's call).

LP 0 is no longer special: a round trip from LP 0 takes as long as from LP 2.

### Result 2: every enqueue call costs about 5 us more, and the work starts at once

| Call (`enqueue_cost`, median) | HAGS off | HAGS on |
|---|---|---|
| tiny kernel launch | 1.34, 1.35 us | 5.99, 6.90 us |
| copy kernel launch | 1.40 | 6.52 |
| copy to host, 8 KiB | 0.88, 0.89 | 5.64, 5.71 |
| copy to GPU, 8 KiB | 0.92 | 5.56 |
| stream write | 0.54 | 4.65 |
| a whole zero-copy mailbox layer | 5.2 | 21.7, 26.2 |

In W3, a train's first write shows in host memory before the CPU has finished
queuing the train, about 25 us before the flush call. Reading, not shown: each
call hands its work to the GPU at once, where with HAGS off the driver may have
held it until the flush (test: W3 with HAGS off). Why each call costs 5 us is
not known. Test: the same trace, with system calls recorded during
`enqueue_cost`.

### Result 3: work beside a held wait or a polling kernel no longer waits for it to end

| Test | HAGS off | HAGS on |
|---|---|---|
| Another stream's op (same context) while stream 1 holds a wait (F) | 155,095 to 206,926 us | 9.4 to 11.3 us |
| The same from a second context (F) | 29,689 to 31,121 us | 9.1 to 9.2 us |
| Another stream's tiny kernel while a polling kernel runs (H) | mean 539 us, max 300,044 | mean 11.1 us, max 251 |
| A frame in a second context while a polling kernel runs (H) | mean 29,625 us, max 63,548 | mean 827 us, max 2,007 |
| A frame in a second context while our mailbox graph runs (G) | mean 4,253 us, max 9,306 | mean 342 us, max 519 |
| A second stream's kernel while stream 1 holds a wait (`concur_check`, 54 cases) | waited in 36 | ran at once in 48, before stream 1 finished in the other 6 |

Beside big kernels nothing changed: a write from a second context took 269.4
us with HAGS off and 268.7 on (F). And a second context's frame beside a polling
kernel still took 4.5 times as long as with no queue work (827 against 184 to
185 us, H). With HAGS on the driver reports one async engine
(`async_engine_count` 1, was 5).

### Result 4: copy-engine changes got cheaper

E15c-diag Part C, GPU time per op with events between ops: copy to host then
copy to GPU 42.3 and 42.7 us, now 7.8 and 7.7. Kernel, copy to host, copy to
GPU: 112 us per layer without events, now 50. A change from the compute engine
to a copy engine and back still costs 24 to 30 us per op (a kernel and a copy
to host in turn: 33.5 and 30.1 us, now 24.7 and 24.0; a kernel and a copy to
GPU in turn: 42.4 and 37.7, now 29.7 and 29.8). Same-engine pairs rose: kernel
then kernel 3.07 to 7.49 and 8.03 us; copy to host twice 4.96 to 8.03; copy to
GPU twice 3.33 to 8.13. Two readings, not tested: the GPU now follows the CPU's
slower enqueue calls (Result 2), or an event record costs like a stream write.

### Result 5: tokens. The mailbox lost its lead; driver sync with zero copy is best

Median us per token, quiet PC, base workers (`out-compare.txt` has every cell):

| Hand-over | HAGS off | HAGS on |
|---|---|---|
| mailbox in a CUDA graph | 8,646 | 9,900 |
| mailbox | 8,840 | 10,401 |
| `host_func` | 9,917 | 9,823 |
| driver sync, zero copy | 9,533 | 9,205 |
| driver sync, copy engines | 10,850 | 9,888 |

- The mailbox pays Result 1 twice per layer: its `signal+up` (the flag to the
  CPU plus the value back, a stream write and a stream wait; this sum does not
  depend on the clock offset, Result 7) went from 8.6 to 44.8 us per layer in
  the graph, 8.7 to 40.2 without. That is 660 to 760 us of the 1,254 and 1,561
  us more per token; the rest is not split.
- Driver sync's `signal+up` went down, 37.7 to 15.1 us, and `host_func`'s 59.5
  to 45.7.
- Best with HAGS on: driver sync with zero copy, 9,007 to 9,265 us on the quiet
  PC (three worker variants) and 8,861 to 9,257 with background load and the
  workers at high priority. Best with HAGS off: the mailbox in a graph, 8,613 to
  8,670 quiet, 8,584 to 8,609 with light load and high priority.

### Result 6: `host_func`'s tail under load comes from the callback's ideal LP, not HAGS

Under background load `host_func` had 69, 102, 58 and 154 slow tokens of 400
with HAGS on, against 0, 3, 4 and 21 off. The cause named for most of them was
"worker off the CPU before its job": 66, 96, 49 and 101 (in the fourth cell 44
more were spread over several layers). The cause is the ideal LP Windows gives
the callback thread when the process starts, which changed between runs
(`out-compare.txt`):

| Run | callback's ideal LP, HAGS off | HAGS on |
|---|---|---|
| quiet | 22 | 2 |
| background load | 3 | 13 |
| NVML reads | 11 | 21 |

- With ideal LP 13 the late workers sat on LP 14, as with ideal 15 in
  E15c-diag; with ideal 21 (NVML runs, HAGS on) on LP 20, as with ideal 11 on
  LP 8 (HAGS off): 209 to 514 late starts (over 1 ms) per run on that LP,
  against 239 to 418.
- With the ideal LP set by the probe, off and on agree: ideal 3: 0, 3 and 32
  slow tokens off against 1, 1 and 21 on; ideal 14: 7, 77, 155 against 7, 103,
  167; ideal 15: 6, 82, 114 against 12, 99, 139; workers at high priority: 0 to
  7 against 0 to 5. Ideal 13 itself, the case of the HAGS-on noise run, was not
  run with HAGS off.

### Result 7: the probe's clock offset is less sure with HAGS on

`e15c_diag` lines up the GPU's clock with the CPU's by stream round trips. Its
error bound was 2.55 to 5.0 us over all token cells with HAGS off and is 15.6
to 26.2 us on, because each round trip now takes about 50 us. Per-phase splits
with HAGS on are unsure by about 20 us, and some come out negative (driver
sync's `signal`, -9.3 to -14.0 us). Token times, and sums of a phase to the CPU
and one back, do not depend on it.

### Found on the way

- **The GPU stayed in low clocks under light sync traffic.** In Part A (round
  trips on one LP at a time, 2 s each), six of the seven windows read 210 to
  330 MHz: about 12,000 trips per second did not raise the clocks. Part A's 60.8
  to 80.7 us is partly that; `wait_anatomy` warms the GPU first.
- **An earlier `host_func` "worse with HAGS on" reading was the ideal LP**
  (Result 6), found before anything was written down.

### What it means for the engine (Alexandria P01, C1)

The owner's PC now runs with HAGS on, so the engine must handle both.

1. **With HAGS on, keep stream writes and waits out of the hand-over** (and
   probably event records: Result 4). A write after other work costs 17 to 26
   us, a satisfied wait about as much, and the mailbox's write and wait per
   layer cost 32 to 36 us more than with HAGS off. The way to test (E15d):
   signal the CPU by a kernel writing to pinned memory, and make the GPU wait
   with a kernel that polls pinned memory (2.0 us per round trip alone).
2. **A polling kernel holds back other streams' kernels only with HAGS off.** With HAGS off it
   held another stream's kernel back by up to 300 ms; with HAGS on that kernel
   took 11 us on average. A second context's frame still took 4.5 times as long
   beside it (Result 3).
3. **Launch fewer calls.** Each enqueue call costs about 6 us with HAGS on, so
   a CUDA graph (one launch for many kernels) matters more. The cost of a graph
   launch with HAGS on is not measured yet.
4. **Zero copy still beats the copy engines**, though changes of engine are
   cheaper now.
5. **With HAGS on, other work runs beside our waits, not beside our big
   kernels.** A frame drawn by a second context took 0.34 ms on average (max
   0.52) beside our mailbox graph, against 4.3 ms (max 9.3) with HAGS off; beside
   a polling kernel, 0.83 ms (max 2.0). Beside big kernels a second context's
   write took about 269 us in both settings.
6. **Set the callback thread's ideal LP to an LP no worker uses, or run the
   workers at high priority, in both settings** (Result 6: ideal 3 was good,
   ideals 14 and 15, workers' LPs, were not).
7. **Today's best with HAGS on is driver sync with zero copy** (9,007 to 9,265
   us per token). A mailbox built on rule 1 is untested (E15d).

### Still open, and the test for each

| Open | Test |
|---|---|
| Why a queue operation after other work costs 17 to 26 us, one interrupt, two DPCs and two System thread runs | Kernel trace with HAGS on, part A (`tools/admin_trace_hags.ps1`; owner's call) |
| Why every enqueue call costs about 5 us more | The same script, part B (system calls during `enqueue_cost`) |
| The modules of System threads 1584 and 1592 | The same trace's thread list |
| Same-engine pairs at 7.5 to 8.1 us: the CPU's pace or the event records | Answered in E15d: most likely the CPU's pace (kernels 1.1 us apart in a graph); event records bring no extra interrupts, but each enqueue call costs a few us more with them |
| The clock offset with HAGS on | Answered in E15d: a polling kernel lines up within about 1 us; the old offset was 8 to 22 us off |
| A mailbox that signals by kernel writes and waits with a polling kernel | Answered in E15d: the fastest hand-off, but it takes GPU time slices from other programs |
| A stream wait followed by a kernel (the mailbox's case): its cost | Answered in E15d: 3.6 to 4.7 us after the CPU's write |
| Whether, with HAGS off, the driver holds queued work until the flush | W3 with HAGS off (a restart, the owner's call) |

### Limits

- One batch and three `wait_anatomy` runs, on one boot. HAGS off was measured on
  the previous boot, about 2 to 3 hours earlier. `who_wakes` ran three times,
  `lp0_poll --idle-trace` twice, the other batch probes once.
- `wait_anatomy` ran only with HAGS on; its HAGS-off comparison is E15c-diag's
  H, E and A2.
- W1 queues 64 wait-and-write pairs per submission, so its smallest delays are
  partly the W2 case. W3 trains are paced by the CPU's enqueue calls while they
  are being queued.
- LP 0's counts come from Windows' performance counters, read per window.

## E15d: the hand-off without the GPU's queue, side by side, and copies beside a kernel

### Question

E15c-hags found that with HAGS on, every write or wait through the GPU's queue
costs 17 to 26 us. Can the hand-off between GPU and CPU avoid the queue (a
kernel writes the signal into pinned memory; a kernel polls pinned memory to
wait)? How much does C2's side-by-side layout save? Do copies run beside a
kernel (C3's prefetch)? And four of E15c-hags's open questions: event records,
the clock offset, a wait followed by a kernel, and the cost of a graph launch.

### How

- 2026-12-12, 00:32 to 01:05, the same boot as E15c-hags (HAGS on). No model
  loaded, the status bar stopped, Task Manager closed.
- `e15c_diag` version 15 adds four hand-offs, a side-by-side layout and a
  better clock line-up; `wait_anatomy` version 4 adds a wait followed by a
  kernel (W1b) and trains with event records and inside CUDA graphs;
  `concur_check` version 5 adds copies in a second stream beside a 50 ms
  kernel. New: `gap_watch` (when does Windows stop a pinned thread) and
  `tpm_poke` (one read-only TPM command at known times).
- Before any run a fresh Sonnet reviewer read the whole change (7 risks, all
  fixed), and a second fresh one checked the fixes (one gap, fixed, and that
  probe ran again).
- Commands: `results/E15d/runs.sh`, `runs-2.sh`, `runs-3.sh`. Every number
  below comes from `python tools/e15d_tables.py` (`out-tables.txt`); the
  details are in `results/E15d/NOTES.md`.

### Words used here

- **Kernel mailbox** (cells km, kg in a CUDA graph): the GPU tells the CPU by a
  kernel's own write into pinned memory; it waits for the CPU inside a kernel
  that polls pinned memory, then copies the CPU's output in. No queue operation.
- **Fused** (fm, fg): the same, but the layer's work kernel itself raises the
  flag when its last block ends.
- **Side by side** (dss, mgs, kgs, fgs): per layer the GPU reads 16 MiB, tells
  the CPU, then reads the other 48 MiB while the CPU works. **In turns**: the
  GPU reads all 64 MiB, then the CPU works.
- **Time slice**: how long the GPU runs one program's work before switching to
  another program that is waiting.
- **Firmware TPM**: the security chip's functions, run by the processor's own
  security processor (AMD's fTPM), not by a separate chip.

### Result 1: the kernel hand-off is the fastest, in every pairing

Median us per token, quiet PC (two runs):

| hand-off | in turns | side by side |
|---|---|---|
| driver sync (ds) | 8,850 / 8,986 | 6,524 / 6,520 |
| stream mailbox in a graph (mg) | 9,756 / 9,840 | 7,499 / 7,172 |
| kernel mailbox in a graph (kg) | 8,589 / 8,471 | 6,412 / 6,217 |
| fused, in a graph (fg) | 8,460 / 8,437 | 6,388 / 6,398 |

- The kernel hand-off's signal and resume take 2.7 to 3.1 us per layer;
  driver sync's 11.4 to 13.4; the stream mailbox's 34.8 to 48.7.
- In every run under the same conditions (quiet, CPU load, both worker
  variants), kg and fg beat driver sync in all 14 in-turns pairings (by 157 to
  721 us) and in all 13 side-by-side pairings (by 112 to 516 us). One cell's
  median moved up to 327 us between the two quiet runs, so the side-by-side
  margin is real but not large.
- The CPU's output reaches the GPU 2 to 4 us after the wait ends (8 KiB copied
  in by the polling kernel). With 16-byte loads instead of 4-byte ones the
  wait and copy together fell from 10.5 to 11.0 us to 5.4 to 5.5 (smoke runs).

### Result 2: side by side saves about 2,300 us per token

Driver sync side by side was 2,150 to 2,525 us faster than in turns in all 13
pairings (24 to 27 %), and the other hand-offs gained about the same (23 to
28 %). That is
the GPU work it hides: the GPU's part of each layer falls from 144 to 152 us to
38 to 43 us, about 107 us times 21 layers. Driver sync side by side pays 4.8 to
6.9 us per layer (median) for the calls it makes before it waits.

### Result 3: a polling kernel takes the GPU from other programs

A second context drew a frame every 16.7 ms (standing in for another program).
Beside the kernel hand-offs, in turns or side by side, its frames took 1.6 to
2.4 times as long as beside driver sync in turns (1 read per frame: 754 to 838
us against 350; 8 reads: 2,845 to 2,892 against 1,746; with our side idle, 164
and 1,171). The rare long copy-ins show why. When the other program's frame was
short, our kernel paused for about its work plus 120 to 140 us (1, 2 and 4
reads: 284 to 286, 427, 713 to 718 us). When the frame was longer than about
1.1 ms, the pause was 1.198 to 1.201 ms, at least 11 times in 4 cells and never
longer among the values printed. That is consistent with the GPU running one context at a time with HAGS
on and switching after a time slice of about 1.2 ms when two have work
(inferred from the pause sizes; no setting or priority was varied). A polling
kernel always has work, so another program gets every other slice: 32 reads
(about 4.7 ms alone) took 9.8 ms beside it. Driver sync leaves the GPU idle
while the CPU works, and other programs use those gaps. This fits E15c-hags's
frame that took 4.5 times as long beside a polling kernel (827 against 184 us;
here 754 against 164).

### Result 4: copies run beside a kernel

A copy in a second stream beside a 50 ms one-block kernel ran at once in all
18 cases: 8 KiB to the host in 9 to 19 us (there and back 14 to 22), 64 MiB
to the GPU in 2.56 ms (26 GB/s). The kernel still took 50.01 ms.

### Result 5: what follows a wait, event records, graph launches

- A blocked wait answered by a tiny kernel: 3.6 to 4.7 us after the CPU's
  write (one reading 9.2), against 26 to 42 us for a write.
- Event records bring no extra interrupts (0.33 to 0.35 LP 0 interrupts per
  kernel with or without them); each enqueue call costs a few us more with them
  (8 kernels and 8 records: 36.0 to 40.3 us; 8 kernels: 33.7 to 34.0). Kernels
  run 3.8 to 4.5 us apart on a stream and 1.1 us apart inside a graph, which is
  consistent with the stream's pace being the CPU's enqueue calls (not
  isolated: 64 kernels in a row cost 6.4 to 6.7 us per call and ran 3.0 to 4.4
  us apart).
- Writes stay 23.8 to 28.2 us apart, inside a graph too.
- A graph launch call: 4.0 to 4.2 us for 8 kernels, 13.9 to 14.0 for 64, but
  29.0 to 63.4 once the graph holds memory operations.

### Result 6: the clock line-up was biased by 8 to 22 us; the GPU clock steps by 1.024 us

A kernel that polls host memory lines up the clocks within 0.85 to 1.25 us
(the old way: 15.7 to 27.0). Its offset differs from the old one by +8.5 to
+22.5 us in 115 of 116 cells (one cell -7.25, inside its old bound of 17.2).
That bias accounts for E15c-hags's negative driver sync phases (here driver
sync's signal reads 1.3 to 2.4 us with the new line-up and the old offset is
10 to 18 us off in those cells; inferred, E15c-hags was not re-timed). The GPU's
clock moves in steps of 1,024 ns (every raw difference is a multiple), so each
GPU stamp in this project is rounded down by up to 1 us.

### Result 7: a slow firmware-TPM request stops every watched core for about 1.7 ms

One CPU-load run stopped with "worker threads did not finish in 300 ms" (one
cell of 56; every other token of that run took at most 42 ms). Three more runs
under the same load did not repeat it, and no Windows log shows a fault. To
find what stops a pinned high-priority thread, `gap_watch` spun one on each of
the probe's 11 LPs for 13 minutes: five times all 11 stopped at the same
moment for 1.6 to 1.8 ms (about once every 2.6 minutes), four times followed
0.33 to 0.41 s later by events from Windows' sign-in service, which uses the
TPM. `tpm_poke` then asked the TPM (AMD's firmware TPM) for random bytes 40
times, 3 s apart: each of the 29 requests that took 21 to 23 ms came with all
11 LPs stopped for 1.5 to 1.9 ms; the 11 fast ones (1.8 ms) stopped nothing.
One command type on one boot, so "every slow fTPM command" is inferred. AMD has documented such pauses (support article
PA-410; fix in AGESA 1.2.0.7, 2022; this BIOS is from 2023). Whether the 300 ms
stall was a long firmware operation is not proven. The probe's error message
now names the stopped thread.

### Found on the way

- The motherboard vendor's utility queries its own processes through
  PowerShell and WMI every 30 s, about 5 s each time. Of the 47 moments when
  one to three LPs (not all) stopped for over 1 ms, 32 start inside those windows,
  which cover a sixth of the time (chance: about 8), so its polling very likely
  causes most single-thread stops of 1 to 5 ms.
- The first review found that the kernel mailbox's "resumed" stamp
  came after its copy-in (the stream mailbox stamps before); fixed before the
  runs, so the phases compare like with like.

### What it means for the engine (Alexandria P01, C1 to C3)

All with HAGS on, a simulated token, and the probe's own second context as
the other program.

1. **Hand-off: the kernel mailbox or fused write in a graph** when the PC is
   not used for other GPU work while the model runs; **driver sync** when it is
   (median 411 to 495 us per token slower in turns, 320 to 384 side by side,
   but other programs keep the GPU's idle gaps). C1 should offer both.
2. **Side by side (C2): yes**, about 2,300 us per token with any hand-off.
3. **Prefetch on a side stream (C3): copies run beside a kernel** (26 GB/s);
   beside a full-GPU kernel is not tested.
4. **A GPU-side wait must be relaunched when it gives up, not end the
   program**: every core stopped for about 1.7 ms every few minutes (likely
   slow firmware-TPM requests), single threads for 1 to 5 ms more often, and once a
   thread made no progress for 300 ms or more.
5. Graphs with memory operations cost 29 to 63 us per launch; without, 4 us per
   8 kernels.

### Still open, and the test for each

| Open | Test |
|---|---|
| What stopped the probe for 300 ms | Not seen again in five hours (below, E15d stall loop) |
| Why a stream write costs about 25 us with HAGS on | HAGS-on admin trace, part A (owner's call) |
| The kernel mailbox with HAGS off | The same cells with HAGS off (a restart, owner's call) |
| Whether the 1.2 ms cap is a time slice, can be changed, or depends on priority | A documented setting; the polling kernel on a high-priority stream; frames with work near 1.2 ms |
| Pauses of 163 to 265 us on a quiet PC | Count them against what the screen draws |
| Single-LP gaps of 15 and 25 ms | The same admin trace |
| Whether a copy slows a full-GPU kernel | `concur_check` with a full-GPU kernel in stream 1 |

### Limits

- One boot, one night, a simulated token (no model), HAGS on only. The "other
  program" is the probe's own second context. The TPM test used one read-only
  command, 40 times.
- A cell's median moves up to 327 us between runs.
- Phases carry the GPU clock's 1 us step and the line-up's 1 us bound.

## E15d stall loop: what stops the probe for tens of milliseconds, and twice for a second

- Date: 2026-12-12, 03:15 to 08:22, the same boot as E15d (HAGS on, display asleep). No model.
- What: E15d's stopping setting (high-priority workers, 12 heavy noise threads, all seven hand-off cells)
  repeated in 607 passes (4,243 cells, 1.7 million simulated tokens) by `tools/stall_loop.py`; the probe now
  gives slow tokens and failures a local clock time and writes the whole token when a GPU-side wait gives
  up (checked against an injected 80 ms stall first).
- Commands and data: `results/E15d-stall/` (`NOTES.md`; `python tools/stall_tables.py` gives every number).

### Results

1. E15d's 300 ms stop did not come back. Each loop failed once: a GPU-side wait gave up after 50 ms. The
   recorded one was a worker pinned to LP 8 at priority 10, off the CPU for 64 ms in the middle of its job.
2. Of 42 tokens over 20 ms in the second loop, 29 were a worker on LP 8 off the CPU for 13 to 50 ms
   (once 64 ms) before or during its job: one to three 15.6 ms clock ticks. LP 8 takes few interrupts;
   what runs there is not known.
3. Some long tokens line up with the motherboard vendor's utility's 30 s PowerShell query (5 episodes within
   1 s after a start, 1.3 expected) and three with the start of a minute; 30 of 42 with nothing logged.
4. Twice a driver wait (`driver_sync` cells) took about a second, the main thread off the CPU throughout;
   one ended 9 ms after a utility PowerShell start. Polling hand-offs never went over 70.3 ms.

### Still open, and the test for each

| Open | Test |
|---|---|
| What runs on LP 8 | An admin trace with context switches across a loop (owner's call); without admin, a loop with the workers off LP 8 |
| Why a driver wait slept a second | An admin trace with GPU events (owner's call); a loop with the display on (owner's call) or with `--gpu-noise` |
| What runs at whole minutes | The same trace |

### Limits

- One night, one setting, display asleep; loop 1 kept no records for clean passes. Timing matches are counts
  against an even spread, partly chosen after seeing the data; what ran instead is inferred, not traced.

