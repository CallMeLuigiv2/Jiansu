# E15c-diag fix check (e15c-diag-10 to e15c-diag-11)

Reviewer: Claude Sonnet, fresh, read only; did not write this code; ran nothing

Files read: bench/e15c_diag.cpp (v11, 2043 lines), the v10-to-v11 diff, bench/probe_common.h diff,
bench/lp0_poll.cpp, bench/concur_check.cpp, bench/kernels.cu, tools/e15c_diag_summary.py,
the review, and the last two sections of results/E15c-diag/NOTES.md.
Line numbers are for the v11 files unless noted.

Count: WRONG 2, MISLEADING 4, MINOR 9, CONFIRMED 20+.

---------------------------------------------------------------------------------------------------

## WRONG

### X1. release_all() makes poll_kernel run (almost) forever. concur_check.cpp:27-31, lp0_poll.cpp:25-30, kernels.cu:87-107
Both probes pass `ddone` (host word g_box[16]) to poll_kernel AND have release_all() write
g_box[16] = 0x7FFFFFFF on die(), Ctrl-C, console close and exit.
poll_kernel checks `*stop`, the 50 ms rule and the 400 ms rule only inside the inner wait loop
(kernels.cu:95-98), and only after `*done >= want` is false. With done = 0x7FFFFFFF the test
`(int)(*done - want) >= 0` is true for every trip, so the kernel never reaches the guards. It answers
trip after trip (one `__threadfence_system` each) until `want` passes 0x7FFFFFFF, which is about 2^31 trips.
The header comment "stops after 400 ms in all" is false in this case.
Failing scenario: Ctrl-C or `die("poll kernel stopped answering")` (lp0_poll.cpp:192) or `die("S1 never ran")`
(concur_check.cpp:150) while a poll kernel runs. release_all() sets stop first and done second, but the
kernel looks at done first on every pass, so stop is not seen. Then the kernel keeps running until the driver
tears down the context at process exit. If the driver cannot preempt it within 2 s that is a Windows GPU
reset, on a GPU another job is using. The likelihood is low and the outcome depends on the driver, but this
breaks the stated safety rule on the exact exit paths the rule is for.
Fix (either one, both is best):
- in the kernel, check `*stop` and the two time limits at the top of the outer loop, not only when waiting;
- in the probes, give poll_kernel its own done word (for example g_box[56]) so release_all()'s
  0x7FFFFFFF never feeds it, and release_all() only sets stop for it. concur_check's "hold" test keeps using
  g_box[16] for the stream wait.
The generated PTX header must be rebuilt if the kernel is changed.

### X2. concur_check "kernel_together" does not hand both streams over back to back. concur_check.cpp:117-125, 140
`launch_s2()` ends with `cuStreamQuery(sd.st)` ("hand it to the GPU", line 122). In kernel_together it runs
BEFORE stream 1 is even launched (line 140). So stream 2 is handed over alone, first, and runs first. The
comment says "queued first, handed over with stream 1 below", and that is not what the code does.
The result column "queued together: S2 - S1 = -0.01 ms (at once)" (NOTES, i-2) is therefore trivially true
("stream 2 was handed over first and ran first"). It says nothing about two hand-offs made at the same time,
which is what v10's old test B did and what the column name claims. The same goes for the second context
(-0.06 ms).
The other two columns (hold, kernel_later) are not affected, so the main finding stands.
Fix: give launch_s2 a `bool hand_over` argument. For kernel_together queue S2 without the query, launch
stream 1, then call `cuStreamQuery(s1)` and `cuStreamQuery(sd.st)` back to back (switch the current context
for the second-context case). Or rename the column "stream 2 handed over first". Re-run before quoting it.

---------------------------------------------------------------------------------------------------

## MISLEADING

### Y1. "spread_over_layers" can hide one event that is split over two phases. e15c_diag.cpp:1101, 1139
`share = worst single-phase excess / token excess`. One 5 ms pause that lands half in `signal` and half in
`cpu` (or `cpu` and `up`) gives share about 0.5 or less, and the token is filed as "spread_over_layers".
The name says layers, but the split can be inside one layer. `worst_phase_cause` is kept, which helps.
Fix: compute the share for the worst LAYER (sum of excess of all phases of that layer), and name the
rule "spread_over_layers" only when that is below 0.5.

### Y2. `sm_mhz` per token is now the last NVML reading, up to 24 tokens old. e15c_diag.cpp:1289-1294
Correct as coded and the code comment says "the last reading". But slow-token and `tok` lines still print
`sm_mhz` as if it were that token's clock. A slow token can show a clock that is 25 tokens (tens of ms) old.
Fix: also print `sm_mhz_age_tokens`, or document it in the summary header.

### Y3. LP 23 is the SMT sibling of a worker. e15c_diag.cpp:504, 1960-1961
Workers are the first LP of every other core: LP 2, 4, ... 22. LP 22 is a worker in the base and
high_priority variants (unless it is the main LP). LP 23 is its sibling. The comment says "not one of our LPs"
and that is true, but the noise thread spins in `cuStreamQuery` on the same core as that worker. The M7
confound (a noise thread on the sibling of a measured thread) moved from LP 0 to LP 22, where it can slow a
worker. Fix: say so in the write-up, or exclude LP 22 from the worker list when `--gpu-noise` is on.

### Y4. Part D (dose) latencies are not comparable with runs before v11. e15c_diag.cpp:1462
`Load` now takes t0 before the submit call (to match Load2). Old `stream2_op_mean/max` and `load` results
for Part D were timed after the flush. Only a note is needed in NOTES.md.

---------------------------------------------------------------------------------------------------

## MINOR

- n1. GpuNoise failure in the middle of a run is still found only after all cells
  (e15c_diag.cpp:2022, `if (gnoise.failed) fatal`). The start-up failure is now caught at once (W3 fixed),
  but a later 1.5 s timeout or launch error leaves the remaining cells labelled "+gpu" without noise.
  Fix: check `gnoise.failed` after each cell.
- n2. The "light noise needs the high-resolution timer" check runs after all cells (e15c_diag.cpp:2023).
  The run is wasted before it fails. Fix: check `noise.no_hr_timer` right after `noise.start()` plus a short
  wait (the threads set it at start).
- n3. `analyse()`: if a slow token has no phases at all (all stamps missing) `wx` stays at -1e18, `share` is
  hugely negative, and the cause "unexplained" is overwritten by "spread_over_layers" (e15c_diag.cpp:1101,
  1139). Only in the missing-stamp case, which `stamps_missing_tokens` reports. Fix: `if (worst && share < 0.5)`.
- n4. `store_lag` (e15c_diag.cpp:866) ends after the store AND the `now_us()` call. A pause after the store
  but before the clock read gives a false "main_thread_paused_before_release". The window is tens of ns. Note only.
- n5. `double d[64], c[64]` (e15c_diag.cpp:785) has no guard on `p.n`. Fine with 24 LPs; add
  `if (p.n > 64) fatal(...)` in `Pool::start`.
- n6. `pin_to()` result is still ignored in lp0_poll.cpp (165, 206, 212, 242, 250, 299, 335, 366, 405, 458) and
  concur_check.cpp (111, 199). Review m2 was fixed only in e15c_diag.
- n7. lp0_poll.cpp:41 `die()` still calls `std::exit(3)` with other threads possibly inside the driver
  (Part 2 threads). concur_check.cpp:43 uses `_Exit`. `CK()` (probe_common.h:421) also uses `exit(2)`.
  Review m3 was fixed only in e15c_diag `fatal()`.
- n8. The first token after each NVML call is not marked, so a delay caused by the call itself cannot be
  separated from other causes (e15c_diag.cpp:1289). `nvml_call_max_us` is kept, so the size is known.
  Fix: add a `after_nvml` field to the token line.
- n9. `ns / 1000.0` in `G()` and `calibrate()` converts a 64-bit nanosecond value to double before dividing.
  If `%globaltimer` is epoch-based (about 1.7e18 ns) the double step is 256 ns, so GPU-clock phase values
  have up to 0.25 us of rounding. Not new (v10 did the same) and small next to the 1 us timer step, but
  `gpu`, `gpu_down` could subtract the integers first. Also `g_cyc_min` prints 0 on Linux (no calibration there).

---------------------------------------------------------------------------------------------------

## Items you asked me to check

### a. W2, the clock line. CONFIRMED
- Sign: `calibrate` stores `off = GPU_us - CPU_mid` (line 978). `G(ns) = x - at(...)` is `GPU_us - off`, which
  is CPU time. Right.
- `Clk::at(cpu_us) = off0 + slope * (cpu_us - t0)`. `G` passes `x - k.off0`, which is the stamp's CPU time
  up to the drift itself (parts per million of seconds, nanoseconds of error). The approximation is sound.
- `slope = (c1.off - c0.off) / (c1.t - c0.t)` with `t` = `(t0 + t1) / 2` of the SAME trial that gave `off`
  (lines 976-979, 984). So `t` matches the offset. The division is guarded (`c1.t > c0.t`, line 1301).
- The systematic part of the offset error (stamp nearer one end of the window) is the same at both ends and
  cancels in the slope. The slope noise is about err/duration, a few ppm at most.
- `clock_drift_ppm = slope * 1e6` is the right unit. `clock_offset_err_us` is now the larger of the two bounds.
- c1 is taken after `g_pdh.stop`, with the stream idle, before the graph is destroyed. Right.

### b. The detector hole in Pool. CONFIRMED (one remark)
Worker loop (lines 619-642): `t = now_us()` is taken before the `gen` read; on "no job" `last = t`; on a job
`wpre = ws - last`, where `last` is the `t` of the previous idle pass. A pause at any point after that pass
(between `last = t` and the next `t`, between `t` and the load, between the load and `ws`) lands in `wpre`.
A pause after `ws` lands in `woff`. A pause between jobs does not matter. Nothing is missed.
False long gap: a pause that ENDS just before the job is posted, within one pass of the loop (about 0.1 us),
gives a large `wpre` with a small skew. The chance is negligible, and the cause rule (`late_pre > h`) uses the
worker with the largest skew, so a small-skew worker is not picked.
Dispatcher side: `post_gap = posted - dispatched` also grows if the dispatcher is paused AFTER the
`fetch_add` and before `posted = now_us()`. Then the workers started on time, but the dispatcher really was
paused, so "dispatcher_paused_while_posting" is still a true statement, only a little loose.
Cause rule order in the CPU phase (lines 1107-1111): late_pre, post_gap, wk_off, cpu_off, then "slow while
running". Right order (most specific first; `cpu_off` covers the dispatcher's own pauses outside the post).
`late_starts_*` (lines 1184-1191): worker idle gap first, then dispatcher, then "neither". Right.

### c. W3, GpuNoise handshake. CONFIRMED
- `reads <= 0`: returns before a thread exists and before the wait loop, so state 0 is never waited on.
- Every exit before the first frame calls `fail()`, which sets `failed` and `state = -1`: pin, context,
  module, function, stream, allocs, timer, launch, the 1.5 s spin, and `q != 0`. So state cannot stay 0 forever.
  A hang inside the driver ends in `fatal` after 10 s (line 575).
- The first frame sets state 1 and is not counted (lines 545-549). `next` is reset. Right.
- `fatal()` is called from `start()` on the main thread, which is fine (it ends the process with `_Exit`).
- The thread cannot outlive `stop()`: `stop()` sets quit and joins. A frame is at most 1.5 s.
- Small gaps: n1 above; the failure paths still leak the context (review m4, left by choice).

### d. W4 and M4 labels. CONFIRMED (see Y1)
- HOST_FUNC signal/down: "callback_thread_late" is the right mechanism (the stamp is read on the driver's thread).
- DRIVER_SYNC start: "launch_or_gpu_start" is right (start = launches + sync).
- `share = wx / (total - med)` is guarded by `total > med` (slow tokens are over 1.5 x median, so true).
- Mailbox `up`: "main_thread_paused_before_release" uses `store_lag > h`. Right (see n4).

### e. M1, NVML every Nth token. CONFIRMED
`k % g_nvml_every == 0` samples at k = 0, 25, 50 ... and `mhz` carries over. `--nvml-every 0` never calls NVML:
`mhz` stays 0, `nvml_us` is empty, and `median_of` / `pct_of` return 0 for an empty vector (lines 1043-1051),
so there is no crash. The call time is measured around the call only. The summary script prints it. See Y2, n8.

### f. M8, big-kernel conditions. CONFIRMED
- Part F (1575-1586) and F2 (1730-1739): kernel, then `StreamWriteValue32(g.st, g.dflag, seq)`, `flush`,
  `wait_or_die(g.flag, seq, 100000)`, `++seq`. `flag` and `done` are reset to 0 and `seq` to 1 at the start of
  every condition (1546-1548, 1713-1715), after the previous condition was drained. `seq` rises by 1 per
  iteration, and the wait is signed greater-or-equal, so it is monotonic and correct.
- The main thread no longer calls `cuStreamQuery` in a loop while stream 2 works (it only waits on host memory),
  so the main thread holds no driver lock. Load2's own spinning `cuStreamQuery(p.st)` remains, but it only
  slows stream 2's thread itself, which is what is measured.
- Drain placement: `drain_or_die(... "end")` comes after `sm_clock()` and before `pin(-1)`/`load.stop()` and
  before the next condition's resets. Right. Deadline 100 ms, safe.
- Load now takes t0 before the submit call like Load2 (1462, and Load2 at 1627). Same rule. Right.
- M8 (b) and (c) are done in concur_check, not in e15c_diag (see X2 for one flaw there).

### g. concur_check.cpp
- S1 seen proves that stream 1's hand-off reached the GPU and S1 ran. That the wait is the next op follows
  from stream order, and the reported `s3_minus_s1` (about 100 ms for the hold) is itself the proof that the
  wait held stream 1. CONFIRMED.
- S2 vs S3 on the GPU clock, `(st[1] - st[0]) / 1e6` ns to ms, same clock for all three stamps. CONFIRMED.
- Verdicts: `ran_at_once` if S2 within 1 ms of its hand-over, `waited_for_stream1` if S2 is no more than 1 ms
  before S3, else in between. Fine for the data seen (10-20 us after S3 vs 25 ms). A second-context slice that
  ends less than 1 ms before X ends would be called "waited". Minor and unlikely.
- Second context: `cuCtxCreate` makes it current; the module, stream and `cuMemHostGetDevicePointer` for
  `st + 1` are made while it is current; the host memory is portable|mapped; the main context is restored at
  line 104 and after every `launch_s2` and drain. CONFIRMED.
- Deadlines: S1 200 ms, hold 100 ms, flag 500 ms, S2 500 ms, drain 500 ms, poll kernel 50 ms. All under 2 s.
- Release on every exit path: `atexit(release_all)`, console handler (Ctrl-C, close), `die()`, `CK()` (exit ->
  atexit). The stream wait is released on all of them. The poll kernel is the exception, see X1.
- X2 above: kernel_together.
- n6: `pin_to(4)` result ignored.

### h. lp0_poll.cpp, `all_trips`. CONFIRMED (apart from X1)
`++all_trips` appears exactly once per trip in poll_window (196), queue_window (236) and the idle-trace slice
(276). It is declared per window or per slice. It is used in `report` (`all / el`, line 158) and in
`trips_per_s` and `interrupts_per_trip` of the slice line (295-296). `trips.size()` is printed as `trips`
(the timed ones). The first trip of poll_window is untimed on purpose (kernel start) and still counted.
`g_box[48] < i` check (201) is right (the kernel's count is at least the CPU's).

### i. Other new code
- `pin()` wrapper: `pin_to` returns `SetThreadAffinityMask(...) != 0` (probe_common.h:247), which is nonzero
  on success. Right. `pthread_setaffinity_np == 0` on Linux. Right. Inside worker threads, `fatal()` from a
  non-main thread is fine (it prints and `_Exit`s the whole process). `pin(-1)` uses the process mask. Fine.
- `std::_Exit(3)` in `fatal`: `release_box()` is called explicitly first, so the skipped atexit does not matter;
  stdout is flushed before. The 500 ms stream wait still runs (and ends at once on a callback thread). CONFIRMED.
- `Noise::no_hr_timer`: atomic, set by the thread, read after `stop()`. Right, but late (n2).
- Clock/pin/`reserve(1 << 20)` changes in lp_window are correct. Reserve is not in `clock_trace` or Load (m9, partly).
- `cell_lps` / `cell_off_cpu` new fields match the summary script keys. The summary script survives a truncated
  last line, closes the file (`with`), and prints Parts D, E, F (`noise`, `load`, `cycles`, `gpu_info`,
  `stream2b_setup`, `clock_slice`, `stream2`, `stream2b`). A line that is valid JSON but has no "test" key
  would raise KeyError; not a case the probe produces.

---------------------------------------------------------------------------------------------------

## Review items: status

Fixed and checked (CONFIRMED): W1 (300 ms, below 2 s; mailbox GPU wait is pending for at most that), W2, W3
(start-up only, see n1), W4, M1, M4 (see Y1), M7 (see Y3), M9 (`sm_mhz_end` sampled outside the timed loop),
M13, M14 (`--only-e`, `--only-f`, stale comment now says [3l], [3l+1], [3l+2]), m1 (slot cleared and a wait for
non-zero, line 967-974; the wait starts after `t1`, so it does not widen the window), m2 (e15c_diag only), m3
(e15c_diag only), m6 (see n2), m7, m8 (see n4), m9 (lp_window and lp0_poll only), m10.
M3: min/max of the five cycle rates printed. The review's second ask (subtract a per-span median baseline
before comparing with `h`) is not done and not on your "left" list.

Left to the write-up by the author (not judged): M5, M6, M10, M11, M12, m4, m5, m11, m12.

NEITHER fixed NOR on the "left" list:
- M2, most of it: `QueryThreadCycleTime` is still called 2-3 times per layer inside the timed spans on the main
  thread and twice per worker; the worker summary (`nth_element`, off-CPU loop) still runs between `r.seen` and
  `r.cpu_end` (only the heap use was removed); the stamp kernels still differ from `copy_kernel` used in
  Part C; no "stamps off" reference cell was added. Only "no heap, ideal processor only for host_func" was done.
- M3's baseline subtraction (above).
- M8 (b)(c) inside e15c_diag Part F: done in concur_check.cpp instead. Fine, but say so in the notes.
- m2 and m3 in lp0_poll.cpp / concur_check.cpp (n6, n7).
- m9 in `clock_trace` and Load/Load2 loops (`trips` there is a fresh vector per slice; no `reserve`).

## Suggested order
1. X1: fix the kernel guard or give poll_kernel its own done word, before the next lp0_poll or concur_check run.
2. X2: split the hand-off for kernel_together, then re-run concur_check; do not quote the "queued together" column until then.
3. n1/n2 (cheap checks), then Y1.
