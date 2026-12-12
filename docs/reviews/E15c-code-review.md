# E15c code review (probe e15c-3)

Reviewer: Claude Sonnet 5.5, read only. I did not build or run anything. I did not write this code.
Files: bench/e15c.cpp (E), bench/probe_common.h (P), bench/kernels.cu (K), results/E15c/smoke2.jsonl (S), LAB-NOTEBOOK "E15c, first piece", bench/memops_check.cpp.

## Summary

1. The mechanisms are mostly implemented as named, and the stream-ordering design is sound on x86. The data check is much weaker than its name: it tests 4 of 8192 bytes.
2. The "handoff_overhead_us_per_layer" column mixes three things: signalling, transport, and enqueue cost. It also depends on a GPU baseline taken at a different clock. S already shows negative values (-142 us).
3. The non-graph mechanisms pay the whole-token enqueue cost inside the timer before the GPU starts. The graph ones do not. The host-function thread is not pinned or recorded.
4. The header claim "every CPU wait has a deadline" is false (several unbounded waits). After a timeout the probe carries on to the next test, which can re-block the GPU and hang.
5. The LP 0 sweep shows a real effect. It cannot say why (hardware, interrupts or DPCs, scheduler). Run order, one sweep and 50 samples per cell limit what the other numbers can support.

## WRONG (a number or a claim is incorrect)

### W1. "Every CPU wait has a deadline" is false, and a timeout is not fatal (E:35-36, 132-135, 371-372, 482-493)
- `release_all` ignores whether `drain` succeeded (E:134).
- `run_token` returns -1 after a failed drain (E:371).
- `token_tests` then prints "timeout" and goes on to the next mechanism (E:490-493). It does not stop the probe or check that the stream is idle.
- The next `run_token` sets `*g.done = 0` (E:331). If any old GPU wait is still queued, it is blocked again.
- The next test then reaches an unbounded `cu.StreamSynchronize` or `EventSynchronize`: `reset_hidden` (E:379), driver_sync (E:339, 343), `gpu_warm` (E:421), `gpu_chain` (E:399). Nothing releases that wait. That is a hang, and it could be a TDR on a display GPU.
- The host_func timeout path (E:348, 353) leaves a driver callback thread that may still run `cpu_layer` on `Sim` while the next test starts. That is a data race.
- Also unbounded: `Pool::run` spins forever (E:93). It is bounded in practice, but the comment says otherwise.
- Fix:
  - On any failed `release_all`, drain, or timeout, print the error, set `done` to 0x7FFFFFFF, wait with a deadline, and abort the whole probe.
  - Replace the blocking syncs with the bounded `drain` loop.
  - Fix the header comment.

### W2. Exit paths leave GPU waits pending (E:400 via P:400-408, `CK` calls `std::exit(2)`)
- A CUDA error after some memops are queued (inside `enqueue_mailbox_token`, E:270-280) exits with waits on `done` still queued and `done` possibly 0.
- Ctrl-C or a closed console does the same.
- I am not sure whether driver teardown then stalls long enough to cause a TDR. It is a risk on a display GPU.
- Fix: register `atexit` and a console-control handler that writes 0x7FFFFFFF to `*g.done`. The pinned memory is still valid at that point.

### W3. The overhead formula is wrong for what its name says (E:495)
- The formula is `(token - 21*(gpu_work + cpu_work)) / 21`.
- It does not subtract the transport, although the matching baseline `gpu_chain_per_layer` is measured (E:436-442) and then never used.
- So for copy_engine the column includes the copy cost, not only the hand-off signalling. In S, the baseline chain is 130 us per layer against 8 us for zero_copy. The mechanism comparison across transports is therefore mostly a transport comparison.
- The inputs come from one baseline taken once, before the tests, under a different GPU clock.
  - S line 125 vs 155: gpu_work is 146.6 us (all_cores) vs 299.6 us (no_core0) for the same kernels.
  - S lines 159-168: 8 of the 10 no_core0 layer_like values are negative, down to -142.9 us.
  - The e15c-3 warm-up (E:413-422) only warms for 300 ms. The tests are light (about 10 ms per token), so the clock falls again as they run. S shows sm_mhz 2820 -> 1290 -> 1500.
  - The "after tests" baseline (E:506-507) is only logged. It is not used in the formula and not flagged when it differs.
- Fix:
  - Rename the column, for example `token_minus_work_per_layer`, and say it includes transport and enqueue.
  - Add a second column that subtracts `gpu_chain` for the same transport.
  - Print the ratio of the before and after GPU baselines on every token line, and mark the cell `unreliable` if it differs by more than about 10%.
  - Better: take the baseline immediately before each mechanism, after a short warm-up at a similar load.

## MISLEADING (correct number, wrong impression)

### M1. data_ok checks only element 0 (E:245, 496; K:27-29)
- `tiny_kernel` changes only `p[0]`. The CPU checks only `h_in[0]`.
- The other 8188 bytes are never touched or checked. They are copied by `memcpy` (E:246) and the copy paths, but any truncated or late copy beyond the first 4 bytes would pass.
- A reordering where the flag becomes visible before the whole 8 KiB has landed (the GPU writes the data, then the flag) would also pass if element 0 arrived first.
- The check does catch a missed wait and a stale transfer of element 0, because the value rises every hop.
- Fix: make the GPU kernel write a per-hop pattern into all 2048 floats (each element = hop number plus its index). Have the CPU verify all of them, ideally outside the timed region for a copy of the data, or accept about 0.3 us. Also verify the final hop of the last token.
- Also: `hops_checked` is 1260 (60 tokens, warm-up included) while `trials` is 50 (E:487, 496-500). They look inconsistent. Report both clearly.

### M2. Enqueue cost is inside the timer for host_func and mailbox, but not for the graph variants (E:346-347, 356-357; E:258-280)
- On WDDM the queued work is not sent until `cuStreamQuery` (E:152, 347, 357, per the notebook).
- So for host_func and mailbox the GPU is idle while the CPU makes about 100 driver calls, and the token time includes all of them.
- The graph variants avoid it. S supports this: zero_copy mailbox is 469 us and mailbox_graph is 263 us, so about 200 us is launch cost.
- This is a real cost in an engine only if the engine cannot enqueue ahead of the previous token. Either way it is not "hand-off cost".
- Fix: report launch cost separately. For example, time the enqueue call (before `StreamQuery`) as its own field, or add a variant where the next token is enqueued while the CPU still works on the last one.

### M3. The callback thread of host_func is unpinned and unrecorded (E:252, 263, 258-267)
- With host_func and host_func_graph, `cpu_layer` runs on a driver thread. It is not the pinned main thread, so the CPU placement differs from the other three mechanisms.
- In all_cores it may land on LP 0 (the slow LP in the sweep), on an LP that already has a spinning worker (E:67-77), or on the SMT sibling of a worker.
- In no_core0 the process mask also moves the driver threads, so the placement effect is mixed with where this thread runs.
- Fix: record `GetCurrentProcessorNumber()` inside `cpu_layer_cb` (a histogram per cell) and in the spinning main thread. Report it. Consider pinning the callback thread (set affinity on first call) as a separate variant.

### M4. all_cores vs no_core0 is not a controlled comparison (E:631-673)
- The worker count changes from 11 to 10, so each worker reads a different share and `cpu_work` differs (S line 126 vs 156 only just agree).
- all_cores has a worker spinning on LP 0 (E:638 puts `c.lps[0]` of core 0 in the pool). That worker is gated by whatever interrupt or DPC work lands on LP 0.
- no_core0 also removes LP 1 and restricts the driver's own threads.
- Order is fixed (all_cores first, always), so the GPU clock, temperature and background state differ between them. S shows the GPU baseline changed 2x between the two placements.
- So differences between the placements cannot be assigned to "core 0".
- Fix: interleave the placements (A B A B), repeat, and use the same number of workers in both (for example drop a worker from a non-core-0 core in all_cores).

### M5. Spinning versus blocking is not shown (E:118-124, 282-291 vs 339)
- Mailbox burns a core in a poll loop. host_func and driver_sync may block or spin inside the driver. The context scheduling flags are left at the default (auto). They are not recorded.
- The JSON does not say how much CPU each mechanism used. A latency win bought with a full core is not comparable to a blocking wait.
- Fix: record process CPU time per token (`GetProcessTimes`) and the context scheduling mode.

### M6. The `baseline` GPU chain is not a floor (E:386-405)
- S line 113: the chain without any waiting costs 130.7 us per layer. S line 115: driver_sync, which does more, costs 2450 / 21 = 116.7 us per layer.
- So the "GPU alone" baseline can be slower than the full hand-off. I cannot tell why (WDDM batching, engine switches, clock state; not sure). It means `gpu_chain` cannot be trusted as a lower bound until the e15c-3 run shows it behaves.
- Also: event timing (E:390, 398) measures GPU time only if the work was submitted as one batch. If WDDM sends it in pieces, the chain includes submission gaps.

### M7. Stream-memory-ops support is undocumented on Windows
- The notebook says old documentation excluded non-Linux, and flag 92 reads 0 (memops_check.cpp:104). The probe relies on behaviour that works on driver 610.88 but is not documented to work.
- The current driver API page (https://docs.nvidia.com/cuda/cuda-driver-api/group__CUDA__MEMOP.html) lists no platform requirement for `cuStreamWaitValue32` and says nothing about graph capture of memory operations. I could not verify the write-barrier flag text there (my fetch did not return it). From memory, the default of `cuStreamWriteValue32` includes a barrier before the write and `CU_STREAM_WRITE_VALUE_NO_MEMORY_BARRIER` removes it. Treat that as unverified.
- Say in the write-up: "worked on this driver and these 2026 builds", not "supported".

### M8. "cold" is not cold for the whole sweep (E:588-590; S lines 4-56)
- The GPU starts in P8 at 210 MHz and is already P2 when the sweep ends. Early LPs (LP 0 first, after the unpinned reps) ran at the coldest state. The warm sweep repeats LP 0 at 22.6 us, so the LP 0 result is real, but "cold" is a drifting condition, not one setting.

### M9. Other JSON items that can mislead
- `cpu_threads: 11` appears in signal_only, where the workers do no work (E:93, 663). They still spin and use power and SMT resources.
- `placement: all_cores` still has a worker pinned on LP 0 (S line 110), and the main thread is on LP 2. State it in the line.
- p10/p90 on 50 samples are the 5th and 45th values. `max` is one sample. In S, one host_func_graph token took 49,626 us (line 152). The probe cannot say how often.
- Time resolution is 0.1 us (steady_clock on Windows is QPC at 10 MHz). RTT values such as 5.9, 6.0 and 4.0 are quantised, and a 0.1 us difference is not meaningful.
- Error lines (E:183, 464, 473, 491) use `printf` without `fflush`. A later `exit(2)` could lose them.
- There is no timestamp or run id in the system line.
- Fixed mechanism order (driver_sync first, mailbox_graph last; copy_engine before zero_copy, E:453-455) confounds the mechanism with GPU state and temperature.

## Per-question answers

### 1. Correctness of each mechanism
- driver_sync (E:335-344): as named. Per layer: kernel, copy down, `StreamSynchronize`, CPU work, copy up.
- host_func (E:258-267, 345-349): correct. `cuLaunchHostFunc` runs `cpu_layer_cb` after the down-copy and before the up-copy, by stream order. The final callback sets the flag after the last up-copy. See M3.
- host_func_graph (E:298-325, 350-354): capture in relaxed mode (value 2 = RELAXED) records a host node. The same function is used. A graph change: kernel arguments and the `Sim*` are captured by value. That is fine here. First graph launch may include a one-time upload; the 10 warm-up tokens cover it.
- mailbox (E:270-291, 355-359): GPU side writes the flag after the down-copy and waits (GEQ) on `done`; the CPU does the work and writes `done`.
  - GPU to CPU visibility: the memory-barrier default on the write, plus x86 coherent DMA into a cacheable pinned buffer (the allocation flags 0x01|0x02 have no write-combining, E:579, 600). Sound on this PC. I could not confirm the barrier text in the docs (M7).
  - CPU to GPU: the CPU stores the data, a release fence (a compiler barrier on x86), then the flag. x86 keeps store order. The GPU wait runs before the up-copy or the up-copy kernel. Sound.
  - `volatile` plus a fence is not a C++ atomic. It is fine on x86 with these compilers (MINOR, E:118-124).
  - GEQ with `(int32)(*p - v)` matches the CUDA wait semantics. The reset to 0 at each token start (E:330-331) is safe only if the previous token is drained and no old wait remains (see W1).
- mailbox_graph (E:360-364): the captured memory-operation nodes worked in S (no error). The values are constants per layer and are correct because `done` restarts at 0.
- Could a test pass data_ok while measuring something else? Yes, see M1. A mechanism that skips a GPU wait would be caught by element 0 (the stale copy has a lower value). A partial copy or partial visibility would not.
- GPU reading CPU-written host memory (zero_copy up path): the kernel launches after the wait in stream order. Not cached across launches in practice. The data check passes. I am not certain of the L2 behaviour for host memory; the check is the only evidence.

### 2. Fairness
- Queued before the timer: nothing is queued before `t0` (E:332). Good.
- Driver calls inside the timed region differ by design (M2).
- A flush is present (`StreamQuery`) for host_func, host_func_graph, mailbox and mailbox_graph. driver_sync flushes through the sync itself. Good.
- The callback thread placement is the main asymmetry (M3).
- Spinning versus blocking (M5).
- Graph capture does change what runs: it removes per-call launch cost and may change how the driver schedules the nodes. The graph and non-graph pairs show that (S).

### 3. The overhead column
See W3 and the negative values in S. It is misleading whenever the GPU baseline was taken at a different clock, when transport is large (copy_engine), and when launch cost is large (non-graph). It also assumes GPU work and CPU work do not overlap, which holds here (strictly serial) but is not true of a real engine.

### 4. Hangs and safety
See W1 and W2. Bounded: the RTT waits (50 ms, E:156), mailbox waits (200 ms each, E:285, 290), host_func waits (500 ms, E:348, 353), `drain` (100-200 ms). Each CPU wait is below the 2 s TDR window, but a series of 21 can add up, and the GPU wait is only released after the timeout. Not bounded: see W1. After a timeout the probe continues, which is the dangerous part.

### 5. The per-LP sweep (E:172-189)
- It shows LP 0 at 18-23 us against 4-6 us for every other LP, including LP 1 (the SMT sibling of core 0). That points to something tied to LP 0 itself (interrupts, DPCs, timer or scheduler work) and away from core 0 as a slow core. It cannot separate those.
- Confounds: LP 0 is tested first after the unpinned reps, in a drifting GPU state (M8). The sweep runs once in one order, 2 reps per LP, back to back. The same thread issues driver calls and polls. The probe has no CPU-only control.
- To answer "is LP 0 slower": add a CPU-only ping-pong between two threads (no GPU) across LP pairs; randomise the LP order; repeat the whole sweep three or more times; and record where interrupts and DPCs run (an ETW trace or `perfmon` DPC and interrupt counters per processor).
- Also run the rtt sweep with the process restricted to no_core0, to check the claim that removing core 0 removes the effect.

### 6. Statistics
- 60 tokens, first 10 dropped, 50 kept, per cell. One run per cell, consecutive in time, fixed order. RTT: 16 batches times 63 = 1008 trips (E:147, 160), not independent (batches are correlated).
- Medians can support: differences of tens of microseconds (for example 120 vs 20 us), as long as the GPU baseline is shown to be stable.
- They cannot support: differences of a few microseconds (host_func vs host_func_graph), any tail claim (p99, stall rate; the 50 ms outliers appear once), or a ranking between cells run minutes apart at different GPU clocks. No confidence intervals.
- Fix: three or more repeats, interleaved mechanism order, 500+ tokens for any tail claim, and report the spread between repeats.

### 7. JSON
See M9, M1 (hops_checked vs trials) and the unused `after_tests` baseline.

## MINOR
- E:118-124: `volatile` is not an atomic; fine on x86 with these compilers.
- E:628-629: if LP 0 is not found, `core0` stays null and "no_core0" excludes nothing but is still labelled no_core0.
- E:512-518: `SetProcessAffinityMask` restricts the process. I am not sure it also moves threads that were already pinned or created earlier. Check by logging `GetThreadGroupAffinity` of the main thread after the call.
- E:496: `60L * kLayers` is a hard-coded literal; tie it to the loop count.
- E:495: the `layers` field says 21, but the overhead divides the final-flag and final-copy cost over 21 layers too.
- P:44-52: the quantile index rounds. Fine for these sizes.
- No `cuStreamQuery` result check at E:152, 347, 353, 357, 363 (an error there is dropped; the wait then times out).
