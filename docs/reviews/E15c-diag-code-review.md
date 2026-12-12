# E15c-diag code review (probe e15c-diag-10)

Reviewer: Claude Sonnet 5.5, fresh, read only. I did not write this code. I ran nothing on the GPU.
I only ran a Python syntax check on the summary script (it parses).
Files read: bench/e15c_diag.cpp (1913 lines), bench/kernels.cu, bench/kernels_ptx.h, bench/probe_common.h,
tools/e15c_diag_summary.py, and the notes in results/E15c-diag/NOTES.md for context.

Note: bench/kernels.cu changed while I was reviewing (a `poll_kernel` was added at the end, 20:11).
e15c_diag.cpp does not use it. I did not review it. The generated PTX header already contains the four
stamp kernels, `%globaltimer`, `membar.sys` and `bar.sync`, so the PTX matches the .cu for those.

Line numbers are for e15c_diag.cpp unless another file is named.

---------------------------------------------------------------------------------------------------

## WRONG (bugs that change a result or a safety property)

### W1. Pool::run may leave a GPU wait pending for 2 s, the same as the Windows GPU timeout (safety)
e15c_diag.cpp:622 `if (t - dispatched > 2e6) fatal("worker threads did not finish");`
In the mailbox and mailbox_graph cells the GPU sits in a stream wait on `done` while `cpu_layer` runs
`Pool::run`. If a worker never finishes, the wait stays pending until the 2 s deadline. Only then does
`fatal()` call `release_box()`. Every other deadline in the file is 50 to 500 ms, and the file header says
"every wait has a deadline below the Windows 2 s GPU timeout". This one is not.
Why it matters: it breaks the safety rule for exactly the cells (mailbox) that hold a GPU wait while CPU work
runs. In practice a hang needs a stuck worker, but the rule is the rule.
Fix: use 200000 (200 ms), the same as `mailbox_cpu`. A real layer is far under 5 ms, so there is no false trip
(heavy-noise stalls seen so far are 5 to 67 ms; if you want headroom, use 300 ms at most).

### W2. The GPU-to-CPU clock offset is measured once per cell and never checked for drift
e15c_diag.cpp:1179 (`calibrate` once, before the tokens), 901-931, and the output at 1137 (`clock_offset_err_us`).
`off` is fixed for the whole cell (500+ tokens, about 1 to 3 s). The GPU `%globaltimer` and the CPU
steady clock are different oscillators. Tens of ppm of drift is normal: 20 ppm over 1.5 s is 30 us.
That is bigger than the medians of the phases that use the offset (signal, up, start, end, down are each
roughly 5 to 20 us).
Effect on conclusions: phase excess is measured against the cell median. A steady drift makes `signal` grow
and `up` shrink (they carry the offset with opposite signs) as the cell goes on. Slow tokens late in a cell
can get `signal` or `up` as their "worst phase", and then the cause "signal_late_..." or "up_late". Slow tokens
early in a cell get the opposite bias. The reported `clock_offset_err_us` only says how well the offset was
found at the start. It says nothing about drift, so the output looks cleaner than it is.
Fix: call `calibrate()` again after the token loop (stream is idle then). Print both offsets and the drift in
ppm. Use a linear offset `off(t) = off0 + slope * (t - t0)` inside `phases()`. If the two offsets disagree by
more than the error bar, mark the cell.

### W3. GpuNoise has no "ready" handshake, so its setup overlaps the first measured cell
e15c_diag.cpp:1877-1878 (`gnoise.start`), 478-544.
`start()` returns at once. The thread then creates a second CUDA context, JIT-loads the whole PTX
(`ModuleLoadDataOpt`) and allocates 64 MiB. That takes tens to hundreds of ms and takes driver-wide locks.
It runs during the first cell's `gpu_warm`, `calibrate` and first tokens.
Effect: the first cell of each `--gpu-noise` setting can show slow tokens and a bad calibration that come from
setup, not from "a compositor drawing frames". `failed` is only checked after all cells (1893), so a failed
context creation is found only at the end, after every cell ran without noise but is labelled "+gpu".
Fix: add `std::atomic<int> ready` (0 = starting, 1 = running, -1 = failed) to GpuNoise. `start()` should
spin or sleep until it is not 0, and the caller should `fatal()` at once on -1. Also wait for the first frame
before the first cell.

### W4. The "cause" text names the wrong thread for host_func cells (and is blank-by-construction for driver_sync START)
e15c_diag.cpp:1041-1045 and 1050-1051; `wait_off` is only set at 816 (mailbox) and 856 (driver_sync).
In HOST_FUNC the `seen` time is taken on the driver's callback thread, not on the main thread. For the
`signal` and `down` phases the code only looks at `wait_off`, which is never set for host_func (always 0).
So every slow host_func token with worst phase signal/down gets "signal_late_main_thread_running" or
"down_late_main_thread_running". The thread that was late is the callback thread. Its off-CPU time during
the wait is not measured at all. Your own notes already read these as "the driver's callback thread is not
ours to raise", so the label contradicts the interpretation.
Same family: for DRIVER_SYNC `t.enqueue` is -1 (never set), so a slow `start` is always "gpu_start" even
though in that mode `start` is launch calls plus the sync.
Fix: for HOST_FUNC use cause names "callback_thread_late" (signal/down) and "callback_off_cpu" if you also
record the callback thread's off-CPU time from its first instruction (`thread_cpu_us` at callback entry vs
the time the GPU stamp says the copy was done). For DRIVER_SYNC START use "launch_or_sync".

---------------------------------------------------------------------------------------------------

## MISLEADING (right as computed, but easy to read wrongly)

### M1. An NVML call runs after every token, between tokens
e15c_diag.cpp:1186 `toks[k].sm_mhz = sm_clock();`.
It is outside the timed span of the token, but it is in the gap before the next token, 510 times per cell,
on the main thread. NVML goes through the NVIDIA kernel driver. It can take locks, cost 10s to 100s of us, wake
the main thread's caches, and the next token always starts right after it. Because EVERY token has it,
nothing in the data can show whether it matters. A real engine would not do this.
Fix (in priority order): sample NVML every 25th token (and log the call's own duration), or sample from the
idle gap between cells, or add `--no-nvml` and run one cell both ways. If slow-token counts are the same,
say so in the notes; that closes this question.

### M2. Instrumentation sits on the critical path inside the timed phases
- cpu_layer: `GetThreadIdealProcessorEx` (a syscall, 725-728), two heap allocations (`std::vector d`, `c`,
  740-757) and `nth_element` run between `r.seen` and `r.cpu_end`. They add to `cpu` and delay the GPU release
  by the same amount, every layer.
- `QueryThreadCycleTime` is called 2 to 3 times per layer on the main thread (723, 767, 813/854) and twice per
  worker (597, 602). It is a kernel call. Each call inside a span also adds a constant (about 0.5 to 1 us)
  to the "off-CPU" figure of that span: 602 takes `we` before the end call, and `c0` is read after `ws`.
- The three stamp kernels write 8 bytes to host memory each (PCIe posted writes), and `copy_stamp_end_kernel`
  adds `__threadfence_system()` + `__syncthreads()` (kernels.cu:78). The chain test uses the plain
  `copy_kernel` (no fence), so Part B and Part C numbers for "the same copy" are not the same kernel.
Effect: every absolute phase number is a little high and the same in every cell, so comparisons between
cells and the excess-based slow-token causes are fine. But do not quote a Part B median as "the cost of the
mechanism" without saying the probe adds some us per layer.
Fix: compute the worker summary after the token (store raw ws/we/woff copies per layer); read the ideal
processor once per thread, not per layer; add one cell with stamps off (plain kernels, no NVML, no off-CPU
calls) and quote its median as the uninstrumented cost.

### M3. Off-CPU time is "not running", not "preempted"
e15c_diag.cpp:394-418. `wall - thread cycles / rate` counts preemption, waiting, and (probably) interrupt and
DPC time taken on that LP (I could not confirm from the docs whether Windows charges ISR/DPC cycles to the
interrupted thread). The label "off_cpu" in the JSON is fine, but the cause text "worker_off_cpu_*" reads as
"another thread took the LP". Only the LP-level interrupt counters can separate the two.
The calibration (max of 5 x 20 ms) gave 3669 to 3698 cycles/us in your runs. That is the 3.7 GHz TSC, so the
counter is TSC-like and the rate is steady. The max biases off-CPU up by at most 1% of a span (about 3 us
on a 300 us GPU wait, 1 to 2 us on a worker job). Fine for the 5 to 67 ms events, not for 10 us ones.
The thresholds in the cause rules (`late_pre`, `wk_off`, `cpu_off` > half the excess) compare raw off-CPU
numbers against an excess, so a baseline of 1 to 3 us never matters for the big events, but it can flip a
small one.
Fix: print the min and max of the 5 calibration rates; subtract the per-span median off-CPU of the cell as a
baseline before comparing with `h`.

### M4. The cause is for the single worst phase, and says nothing about how much of the excess it explains
e15c_diag.cpp:1020-1060. A token that is slow because the GPU clock dropped (many layers each +20 us) still
gets one worst phase and a cause name made from raw numbers. The output has no "share of the token's excess
that this phase explains".
Fix: add `worst_share = wx / (t.total - med)` to each slow token and call the cause "spread" when it is below
0.5.

### M5. Absolute values of signal / up / start / end / down depend on the clock offset (+/- best/2)
e15c_diag.cpp:924, 929. The error bar `best/2` is a true bound (the stamp lies between t0 and t1), so it is
honest. But the stamp is the first thing in a chain that continues with kernel end and flag write, so the
stamp is probably nearer to t1 - (kernel + flag latency) than to the midpoint. The offset error is likely
systematic, not random, and `signal` and `up` carry it with opposite signs. `gpu_down`, `gpu` and `up_gpu`
are free of it (GPU clock only, or CPU clock only; `up_gpu` is mixed, see below).
Fix: when quoting, say "signal + up" together (the offset cancels in the sum) or quote them with the bound.
Note the `%globaltimer` granularity too (1 us on many consumer GPUs); print the smallest step seen in the
calibration stamps.
Also: `up_gpu` (non zero-copy) is `G(gdone[l+1]) - cpu_end`, so it carries the offset, but it has no sibling
phase to cancel against.

### M6. In driver_sync the "up" phase includes the next layer's launch calls
e15c_diag.cpp:849-858 and 966. `from_host(l)` is enqueued, then the CPU launches layer l+1's two kernels,
and only then `cuStreamSynchronize` flushes everything. On WDDM the GPU probably does not see the
`from_host` kernel until the flush. So `up` for driver_sync is CPU launch time as much as signal transport.
This is real behaviour of that mechanism, but the name hides it.
Fix: call it "up_and_next_launch" for driver_sync in the JSON/summary, or add a `flush(g)` after
`from_host` (and say that it changes the mechanism).

### M7. GpuNoise is pinned to LP 1, the SMT sibling of LP 0 (Ryzen 5900X)
e15c_diag.cpp:484. LP 0 takes all GPU interrupts; LP 1 is the other thread of the same core. The noise
thread spins in `cuStreamQuery` there for up to a few hundred us per frame. That shares the core with the
interrupt handler and with the "slow LP 0" effect you are studying. Our workers use the first LP of other
cores, so they are not affected, which is good, but any statement about LP 0 under GPU noise is confounded.
Fix: pin the noise thread to a core that is not core 0 and not one of ours (e.g. LP 23), or leave it
unpinned, and say which.

### M8. Part F, same-context blocking: CPU-side lock contention is not ruled out in the big-kernel condition
e15c_diag.cpp:1464 (stream2_test), 1611-1612 (stream2b_test) with the Load/Load2 threads at 1351 and 1512.
- In "stream1_holds_a_wait" the main thread sleeps (no CUDA call), and Load/Load2 run alone. So a stuck stream-2
  op there is not caused by a driver lock held by the main thread. That conclusion stands.
- In "stream1_big_kernels" the main thread spins on `cuStreamQuery(g.st)` while Load2 spins on
  `cuStreamQuery(p.st)` (kernel variant). Same-context calls can share a driver lock; a second context has its
  own. So "same_context slower than second_context" in that condition can be CPU-side contention, not GPU
  blocking.
- The test never proves that stream 1's wait was actually pending on the GPU while stream 2 ran. If the
  driver kept the wait in a user-mode queue, "stream 2 not blocked" would be a false negative.
- Load measures from after the flush (t0 at 1356), Load2 from before the launch/flush (t0 at 1505). Their
  numbers are not comparable.
- A stuck op is shown only by mean and max. Part F2 cannot tell "stream 2's kernel started during the hold
  but its result reached us late" from "the GPU did not start it".
Fix: (a) for the contention check, run "big kernels" with the main thread waiting on host memory (poll a flag
written by a trailing `StreamWriteValue32`) instead of `cuStreamQuery`. (b) Use `stamp_kernel` as stream 2's
op and log GPU time next to the CPU submit time: a stamp inside the hold window proves it ran on the GPU. (c)
Before the hold, enqueue a tiny kernel with a stamp ahead of the wait and read the stamp to prove the
submission reached the GPU. (d) Use the same t0 rule in both loaders.

### M9. Part F conditions differ in GPU clocks, not only in what stream 1 does
e15c_diag.cpp:1421-1477, 1580-1627. "alone" and "holds_a_wait" leave the GPU nearly idle for 1.2 to 1.5 s,
"big_kernels" keeps it busy. The GPU can drop its clocks within that time (Part E exists because of this) and
no sm clock is recorded for stream2/stream2b rows.
Fix: sample `sm_clock()` just before leaving each condition (outside the timed loop) and put it in the JSON.

### M10. Dose test: the load thread shares the context with the measured stream
e15c_diag.cpp:1327-1377. The "interrupts per op" idea is GPU-side, but the Load thread also calls
`cuStreamQuery` on the same context as the main round-trip thread, at up to flat-out ("max"). Higher load levels
may slow the main thread's CUDA calls through a lock, not through interrupts on LP 0. Same fix as M8(a) for a
control, or just say it in the write-up.

### M11. Part C: the events themselves create the engine switches, and idle gaps count as op time
e15c_diag.cpp:1204-1249, 1257-1271. `cuEventRecord` after a copy forces a copy-engine to compute-engine
hand-off, so "per-op time with events" includes it. You already print `per_layer_without_events_us`, which is
the right control, so keep quoting both side by side. Also, `EventElapsedTime` counts GPU idle time if the
driver submitted part of the chain before the CPU finished enqueuing it (63 ops enqueued at a few us each).
Check once: sum of `op_us_median` per layer should be close to `per_layer_with_events_us`; a large gap means
idle time was counted.

### M12. tail_cell: the 1.5 x median rule and per-phase medians pool all layers
e15c_diag.cpp:1014 and 1003-1004. Fine for slow-token detection, but the phase median pools layer 0 (no
`gpu` phase, cold) with the rest, and `start` has one sample per token. It is a reasonable choice. Just note
that "p99 of a phase" is over layers x tokens, not tokens.

### M13. lp_window drops the first trip of every batch of 64
e15c_diag.cpp:226 (`if (i > 0)`), 244 (`trips.size() / el`). `trips_per_s` is low by 1/64 (1.6%) because
those dropped trips are in `el`. The notes compare trips/s with interrupts/s ("38,949 vs 40,352"). The gap
is bigger than the real one by 1.6%. Fix: divide by `(trips.size() * 64 / 63)` or count all 64.

### M14. Naming: `--only-f` runs stream2b_test (F2) only, and Part F (stream2_test) runs under `--only-e`
e15c_diag.cpp:1676-1686, 1797-1811. Easy to run the wrong one and misfile results. The stale comment at
line 668 (`[2l] work done, [2l+1] resumed`) also still describes two slots per layer.

---------------------------------------------------------------------------------------------------

## MINOR

- m1. Calibration reads `s.gst[kCalSlot]` right after seeing the flag, without clearing it first (921).
  If the stamp write ever lands after the flag write (the kernel ends, then the memop writes, over different
  paths), the old stamp from the previous round is read. That value is smaller, so it can win the "shortest
  window" test with a wrong offset. Fix: clear the slot before each round, spin briefly until it is non-zero,
  and require stamps to increase. Probability is low; cost is nothing.
- m2. `pin_to()` ignores the return of `SetThreadAffinityMask` (probe_common.h:247). On a PC with fewer LPs than
  the probe uses (LP 13 in Part A, LP 6 in Load), a failed pin leaves the thread unpinned and the label
  wrong. Fix: check and print an error or `fatal`.
- m3. `fatal()` and `CK()` call `std::exit()` while other threads (Pool workers, Load, GpuNoise, driver callback
  thread) are still running inside nvcuda. The GPU wait is already released (atexit `release_box`), so it is
  safe for the GPU, but exit can hang in DLL detach. When the exit is requested from the driver's host-function
  thread (Pool timeout inside a callback) this is more likely. Fix: after `release_box()` and the stream wait,
  use `std::_Exit(code)` (or `TerminateProcess`). Note `cuStreamQuery` inside a host function returns an error
  at once (not permitted), so `fatal()` from a callback skips the 500 ms wait. That is harmless.
- m4. GpuNoise failure paths `return` with the second context, module, stream and buffers never destroyed, and
  the context current on the exiting thread (498-541). Leaks only. `sm = 46` is hard-coded (496); use
  `DeviceGetAttribute` like the main code does.
- m5. stream2b_test creates a second context, a priority stream and a module and never destroys them
  (1550-1569). Leak only; process exit cleans up.
- m6. If the high-resolution waitable timer is not available (Noise 434-435, GpuNoise 499-500), the fallback
  timer sleeps on the 15.6 ms Windows tick, which is the same artifact you already fixed once in the
  GpuNoise poll. `gpu_frames_per_s` in the `noise` line shows it afterwards, but nothing stops the run.
  Fix: if both `CreateWaitableTimerExW` calls give the plain timer, print an error field and stop.
- m7. `analyse()` does not report how many tokens had missing stamps (a `gdone[l] == 0` silently drops the
  phase, 955-977). If stamps stop landing the phases just go missing. Fix: count and print
  `stamps_missing`.
- m8. In mailbox mode the time between `r.cpu_end` and the store to `g.done` (815-818) is not measured. A
  preemption there is reported as "up_late" with no off-CPU evidence. Fix: take `thread_cpu_us()` again after
  the store and put the off-CPU time into the layer record (`up_off`).
- m9. `trips.push_back` inside the round-trip loops (227, 1399) reallocates occasionally. It is outside any
  one trip's timing but it delays the next trip's start (the GPU wait is already pending, so the trip is
  still measured correctly). Use `reserve(1 << 20)` anyway so the allocator is never touched in the loop.
- m10. tools/e15c_diag_summary.py: (a) it dies on a truncated last line (a run that was stopped with Ctrl-C),
  `json.loads` at line 16 has no try/except; (b) it prints nothing for `stream2`, `stream2b`, `stream2b_setup`,
  `clock_slice`, `load`, `cycles`, `gpu_info` (Parts D, E, F). It silently drops them, so a summary of an `--only-f`
  run is empty; (c) the file is not closed. The reordering of `cell_off_cpu` and `cell_lps` after `tail_cell`
  is correct for the order the probe prints them.
- m11. `a2_window` "hold_one_wait", Part F and F2 holds sleep in 1 ms steps for 200 to 300 ms. Each sleep may
  last a whole 15.6 ms tick. That is fine here (the hold length only needs to be long, and nothing is
  timed inside), just noting that the hold is "at least" 200/300 ms.
- m12. Pool workers and Noise threads are `std::thread` objects that are never joined on `fatal()` paths. This is
  fine because `exit()` does not unwind the stack, but a future `return` in `main` before `stop()` would call
  `std::terminate`.

---------------------------------------------------------------------------------------------------

## CONFIRMED (checked and found correct)

Measurement arithmetic
- Stamp slots: `gpu_layer` writes slot 3l, `to_host` slot 3l+1, `from_host` slot 3l+2, calibration slot 63 =
  3*kLayers (e15c_diag.cpp:694, 701, 715, 44, 907). Nothing overlaps (max used before calibration is 62). The
  host buffer is 4096 bytes, far more than 64 slots.
- `run_token` clears slots 0..62 before every token (843). Slot 63 is only used by `calibrate`. The stamps are
  read only after `drain_or_die`, so every kernel and write is complete (880-884).
- Offset sign: `off = GPU_us - mid(CPU)` (924), so `G(ns) = ns/1000 - off` is CPU time (953). Right.
- Phase formulas in `phases()` (951-979) are right in sign and in which clock they use: start, down, gpu_down,
  signal, cpu, up, gpu, up_gpu, end. `gpu` and `gpu_down` use only the GPU clock; `cpu` only the CPU clock.
  `P_GPU` is stored under layer l+1 and `P_END` closes layer 20 using `tend = t0 + total`. Right.
- Zero-copy vs copy-engine split: with no 3l+1 stamp the code falls to `down` and `up_gpu`. Right.
- `kCalSlot` stamp kernel and flag order in `calibrate`: the stamp is taken after the CPU's release and before
  the flag write, so it lies in [t0, t1]; `err = best/2` is a true bound for the offset at calibration time.
- Kernels: `tiny_stamp_kernel`, `copy_stamp_kernel`, `stamp_kernel`, `copy_stamp_end_kernel` write the right
  slot and use `%globaltimer` (PTX shows `mov.u64 ... %globaltimer`). `copy_stamp_end_kernel` needs the whole
  copy in one block: the launch uses `n = 512` threads (703), which is within the 1024 limit and `i < n`
  covers every thread. PTX has `membar.sys` and `bar.sync` there. The stamp is taken after the fence, so it is
  "copy done and visible".
- Data check: `data_ok` compares `h_in[0] == last + 1` and the pattern, and counts hops = tokens x layers.
- Event counts: at most 1 + 21 x 3 = 64 events, `ev[72]` is enough. `per_op[(e-1) % ops_per_layer]`
  indexes right for 2 and 3 ops per layer.
- Histogram: bins match `hist_edges_us`; last bin is [100, inf).
- PDH: `PDH_MORE_DATA` = 0x800007D2 is right; `_Total` is skipped (name starts with `_`); rate counters get
  their first sample in `start()` and the second in `stop()`. Counter names in JSON match what the summary
  script reads.

Threads and races
- Pool fields `ws/we/wpre/woff`: each worker writes only its own index before `finished.fetch_add(release)`;
  the dispatcher reads after `finished.load(acquire)`; the next job starts only after `cpu_layer` is done
  reading. No race. `job_off/job_bytes/next_off` are written before `gen.fetch_add(release)` and read after
  `gen.load(acquire)`. Right.
- Worker "gap before start": `last` is refreshed in every idle iteration, so `wpre` is the time since the last
  idle iteration when the job was seen (about 0.1 us normally). I found no case where a stale `last` gives a
  false large gap, because the dispatcher cannot start job N+1 before the worker's first idle iteration after
  job N (one GPU round trip passes in between).
- Late-worker choice: the worker with the largest `ws - dispatched`; `late_pre`, `late_lp` come from the same
  index. Right.
- `Load`, `Load2`: `sum_lat`, `max_lat` are plain doubles written only by the thread and read only after
  `stop()` (join). No race. `GpuNoise` `sum_frame_us`, `max_frame_us` likewise are read after `stop()`
  (1891-1898). `ops`, `frames`, `failed`, `quit` are atomics.
- HOST_FUNC: `LayerRec`/`TokenRec` writes on the callback thread are published to the main thread by the
  `token_done_cb` release fence and the `wait_or_die` acquire. Right.
- The GpuNoise poll is a spin (no sleep) while a frame runs (513-519); frame time is launch to completion
  (504, 520). The 100 ns unit conversion for the timer (`w * 10`) is right.
- Noise light mode: high-resolution timer flag 0x2 is right; `wakes` is counted after the 100 us burn.

Safety
- Every GPU stream wait is on `g.ddone` with GEQ. `release_box()` writes 0x7FFFFFFF there, which satisfies
  every `seq` and `l + 1` the probe uses (signed 32-bit compare). It runs from `fatal()`, from `atexit`
  (which covers `CK()` exits, line 1689), and from the console handler (Ctrl-C, close, logoff, shutdown). The
  box pointer is set before any wait is queued (1744).
- Waits and holds: a2 hold 300 ms, Part F hold 300 ms, Part F2 hold 200 ms, mailbox layer 200 ms, flag waits
  50 ms, drains 100 to 200 ms. The only deadline at 2 s is W1.
- Load, Load2, GpuNoise and Noise never wait on a value that the main thread controls, so they cannot keep
  the GPU blocked if the main thread dies. The only thing they can leave behind is a stream write to host
  memory.
- Second context: `cuCtxCreate` makes it current on the main thread, the code then loads its module, creates
  its stream, gets the device pointer for the host flag (the host allocation is PORTABLE, so it is valid in
  both contexts) and restores `g.ctx` with `CtxSetCurrent` (1560-1568). Load threads set their own current
  context. I found no case where the main thread keeps the wrong context.

Parts
- Part A: the trip is `*g.done = seq` to flag seen, timed with `steady_clock`; the pin is set before the loop and
  undone after; counters bracket the same window; `sm_mhz_end` is honestly named. The NVML call is after the
  counters stop.
- Part A2: each condition resets `flag`/`done`; `write_values_flagwait` waits for `v - 1` (the last value
  written), right; the thread is on LP 4 so LP 0 has none of our threads.
- Part E: NVML is read once per 100 ms slice, after the slice's trips, so it is outside every trip.
- Part B timing region: from `t.t0` to `t.total`; printing and analysis happen after all tokens; no `sleep`,
  allocation or NVML call is inside a token except the items listed in M2.
- Summary script: reads the keys the probe prints; syntax OK (`ast.parse`).

---------------------------------------------------------------------------------------------------

## Suggested order of work
1. W1 (one-line change), W3 (ready handshake), W2 (second calibration + drift).
2. M1: run one cell without the per-token NVML call and compare the slow-token count.
3. W4 and M4 (cause labels and share), M2 (one stamps-off cell).
4. M8(a)(b)(c) before writing "a pending wait on stream 1 blocks stream 2 in the same context".
