Check of bench/memops_check.cpp and its notebook entry by a second model (Sonnet), which did not write them.

Date: 2026-12-11. I read the code and the "E15c, first piece" entry. I ran the built probe 5 times (under a second each). I built nothing and ran nothing else on the GPU.

## Verdict

The headline holds. The GPU stream wait and the GPU write into pinned host memory work on this PC, and the median round trip is about 4.1 us. In my 5 runs the median was 4.10 us every time. I did not see the 23 us mode.

The code has four real faults and the notebook leaves out the tail. None of them breaks the median. All of them matter before the number is used as a design input.

## What I ran

Five runs. Median 4.10 us each time. p10 4.00. p90 4.30 to 4.50. Minimum 2.7 to 2.9 us. Maximum: 28.7, 42.6, 161.4, 161.4, 316.2 us. All 2,048 trips completed in every run. All five runs reported `works: true` for the wait test.

## Findings

### BUG: the "held" test does not prove the wait held (lines 144 to 148)

`held` is `box[0] == 0 && cuStreamQuery(st) != 0`. On Windows the driver may not have sent the queued work yet (the code says so itself, line 167). If the work is still queued on the CPU side, `box[0]` is 0 and the query says "not ready" for the wrong reason. The query is also what forces the work out, and it runs after the `box[0]` read. Then `box[1] = 1` is set at once. So this test would also pass if the wait were a no-op.

The mailbox test (part 3) does prove the wait holds, but only by side effect. If the waits were no-ops, the GPU would write 1 to 64 in a burst and the CPU would miss values and time out. It did not. So the conclusion "the stream held until the CPU wrote the flag" is true, but the notebook should cite part 3 as the proof, or the code should flush first, wait, then read.

Fix: call `cuStreamQuery` once, sleep 20 ms, then read `box[0]`. A write of 7 before the flag would then show a broken wait.

### BUG: the "every wait is bounded" claim is false (header, lines 13 to 14)

The CPU spin loops are bounded at 50 ms. The GPU side is not. `cuStreamSynchronize` at line 149 runs even when `released` is false, and it has no timeout. If the GPU never saw the flag, the program hangs on a stream that is stuck, which is the Windows 2 s reset case the comment warns about. Line 180 has the same exposure.

### BUG: the cleanup after a timeout does not release the queue (line 175)

`box[1] = 0xFFFFFFFF` is described as releasing anything still queued. The waits use EQ (flag 0x1). They match only their own sequence numbers. 0xFFFFFFFF matches none of them. The queued waits stay stuck until the process exits. Use a GEQ wait (flag 0x0) in an engine so that one large value frees all of them. For this probe, writing each pending value, or destroying the context, is the cleanup.

### OVERCLAIM: the notebook gives the median and minimum, not the tail

My maxima were 29 to 316 us. The cause is in the code. Trial 0 of every batch starts right after `cuStreamQuery`, so the GPU may not have started the queued waits yet. That trial measures submission delay, not the hand-off. There are 32 such trials in 2,048 (1.6 percent). They do not move the median or p90. They do mean any p99 or max from this probe is not a hand-off number. Drop trial 0 of each batch, or sleep about 1 ms after the query, and report p99.

For a token that crosses 21 or 40 times, a tail matters more than a median. The entry should say the tail was not measured cleanly.

### OVERCLAIM: "against 100 to 120 us" is not the same thing (entry, "For comparison")

The 100 to 120 us from E15a is: 8 KiB copy up, a tiny kernel, 8 KiB copy down, then wait. The 4.1 us is one flag, one write, one flag back. No data moves and no kernel runs. The entry lists "the hidden state moving through the mailbox" as not yet measured, which is honest, but the comparison line puts the two side by side without saying so. The mailbox will cost more than 4.1 us per crossing in an engine.

### OVERCLAIM: "learned on the way" for the 2 s reset

The test never produced a reset. Every wait is bounded and the 2 s limit is from Windows documentation. It was not observed here. Say "known from Windows documentation, not tested". The statement that the driver holds queued work until forced is a fair reading of one observed timeout, and it matches known WDDM behavior, but it is an inference.

### UNVERIFIABLE: the 23 us run

I cannot check "12 of 13 runs". I did not see it in 5 runs. A run with a median of 23 us means almost every trip was slow, so it is a state, not a spike. A GPU or PCIe link that had not left its low-power state is a plausible guess. It is only a guess. Log GPU clock and link generation at the start of each run so the cause can be seen next time.

### Memory ordering and visibility: no fault found, one portability NIT

- The mailbox is allocated with flags PORTABLE | DEVICEMAP. That is ordinary cached host memory, not write-combined. CPU reads of GPU writes and the reverse are fine on x86.
- `volatile` stops the compiler from caching the flag. It gives no ordering on its own. On x86 a 32-bit aligned store and load are enough here. On ARM or any non-x86 host this code would need atomics or fences. The Linux branch of the code makes that a live question. (NIT)
- `cuStreamWriteValue32` is called with flags 0. By the header, a write normally includes a memory fence before it, so earlier GPU writes (such as a hidden state) are visible before the flag. That is the safe choice, and the 4.1 us includes it. The header says the no-fence flag is not supported in the v2 API, so there is no cheaper option to try here.

### EQ wait: could it pass early or late?

- Early: no. The CPU raises `box[1]` to `seq` only after it saw `box[0] == seq - 1`. Each wait is for a value not yet written. The start value 0 never equals a wait value (they start at 1). After a batch, `box[1]` holds the last value (64, 128, ...) and the next wait is for the next one. So no wait can pass early.
- Late: only by the GPU polling period. That is the thing being measured.
- A wait for an exact value can be missed if the CPU writes two values quickly. This design never does that. An engine should use GEQ with an increasing counter so a late GPU cannot miss one.

### Queuing 64 waits ahead: does it bias the timing?

It makes the number a best case, and that is also what a mailbox engine would do. The GPU is already inside wait i when the CPU writes. So the 4.1 us excludes the cost of getting into a wait. In an engine, waits sit between kernels, so the GPU arrives at a wait when the kernel before it ends. That case is not measured. The notebook lists it under not measured. Fine. It should also say the number is a steady-state best case.

### Warm-up

Batch 0 is excluded (`if (batch > 0)`). 32 batches of 64 give 2,048 trials, which matches the notebook. The warm-up is one batch of 64 trips, about 0.3 ms. It does not wake a GPU from a low-power state. The entry says GPU idle in P8, so the 4.1 us is what P8 gives, which is a useful fact. It is not the full-speed figure.

### Is "works" decided correctly?

- `memops_write`: yes. It needs return code 0, a successful synchronize, and the value 42 in host memory.
- `memops_wait`: weak, see the first BUG.
- `mailbox_rtt`: yes. A missed or early wait gives a timeout or a wrong order, and the run stops.

### Attribute numbers and flags

I checked them against the CUDA 13.1 `cuda.h`. 19 is can-map-host-memory. 92, 93 and 94 are the three V1 flags. 122 and 123 are the 64-bit and wait-NOR flags. EQ is 0x1. PORTABLE is 0x01 and DEVICEMAP is 0x02. The `_v2` entry points are the current names. All correct. The V1 flag reading 0 while the calls work fits NVIDIA's own text: the CUDA 11.7 documentation says "The V1 API is disabled by default" and "The V2 APIs are available by default on all platforms."

### NIT list

- Return codes of `cuInit`, `cuStreamCreate` and the loop's wait and write calls are not checked. A failed call would show up only as a timeout.
- The timer step is 0.1 us (values print as 4.00, 4.10, 4.30). That is fine for 4 us. It makes the 2.6 to 3.2 us minimum coarse.
- The primary context is retained and never released.
- The notebook gives the code name and the date but not the code version or a run count in the E15a style. Add them.

## What would make the entry safe to build on

1. Fix the three code faults above and re-run.
2. Add p99 and max to the entry, with trial 0 of each batch dropped.
3. Say in the comparison line that the 100 to 120 us includes copies and a kernel.
4. Change "learned" to "known from Windows documentation" for the 2 s reset.
5. Log GPU clock state per run, and run once with a kernel stream and busy CPU threads before using 4.1 us in the expected effect of the proposal.
