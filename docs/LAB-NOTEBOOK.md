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

**Not measured yet (the rest of E15c):** the round trip while the GPU runs
kernels and the CPU threads are busy; the hidden state moving through the
mailbox; the 23 us mode (which core the waiting thread runs on is the first
suspect); the same hand-off done with `cudaLaunchHostFunc` in a CUDA graph (how
KTransformers does it); hardware-accelerated GPU scheduling on.
