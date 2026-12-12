# E15c-diag fix check 3 (who-wakes-2, concur-check-4, spin_kernel, e15c-diag-13 callback_ideal)

Reviewer: Claude Sonnet, fresh, read only; did not write this code; ran nothing

Files read: bench/who_wakes.cpp (449 lines), bench/concur_check.cpp, bench/kernels.cu (spin_kernel, gpu_now_ns),
bench/kernels.ptx and kernels_ptx.h (spin_kernel present, newer than kernels.cu), bench/e15c_diag.cpp (v13, a copy
in the scratchpad is identical), the v11-to-v13 diff, results/E15c-diag/final-k.jsonl, final-k-rep2.jsonl,
final-k-rep3.jsonl, final-i.jsonl, final-b-callback_ideal_14/15/3.jsonl, the last section of NOTES.md, fix-check-2.
I read the JSON files with a small read-only script (no probe was run). Line numbers are for the current files.

Count: WRONG 0, MISLEADING 5, MINOR 6, CONFIRMED 14.

---------------------------------------------------------------------------------------------------

## WRONG

None found. No privacy leak, no safety hole, no number in a result file that is computed wrongly.

---------------------------------------------------------------------------------------------------

## MISLEADING

### M-1. "wakes once per hand-over" is not the unit the data show. NOTES.md (who-wakes-2 paragraph); who_wakes.cpp:1-19 (header)
What the files say (cs per submission, all three runs):
- write_each / kernel_each (1 op or 2 ops, 1 submission): 1.00-1.02.
- round_trips (64 completions in 1 submission): 1.03.
- copies d2h only (64 copies in 1 submission): 1.015-1.017.
- 64 kernels in 1 submission: 2.5, 3.9, 3.2 (events: 3.4, 3.7, 3.2).
- copies alternating d2h/h2d (1 submission, 65 ops): 63.7, 64.1, 64.5.
So one hand-over (one flush) gives 1, 3 or 64 wakes. The sentence "once per hand-over" is true only for the rows with one packet.
The unit that fits is "once per packet the driver sends to the OS", and the driver decides where packets end (engine switch,
batch size). The author's own second half ("once per op when copies alternate") already says this.
Two further limits:
1. The test cannot tell WHEN the thread is woken. Each submission has one submit (our flush, a system call) and one completion
   (GPU interrupt, DPC). Both happen once per packet, so "1.00 per submission" fits a wake on submit and a wake on completion equally.
   The round_trips row is the only hint: 180,000 stream-write completions per second, but only 2,900 wakes. That says single
   completions inside a packet do not wake it. It does not say submit-side vs completion-side.
2. The header comment (who_wakes.cpp:5-9) still says "the DPC on LP 0 wakes a thread for each completion". The round_trips row contradicts
   "each completion". Update the comment.
What is solid: one thread (System, tid 1660, priority 16, base 16, the same tid in all three runs) accounts for the extra switches.
write_each: all threads 34,438 cs/s minus the idle baseline of about 6,000 = 28,400, against that thread's 28,668.
Fix: say "once per packet sent to the GPU scheduler; one packet per submission in the simple kinds; one per engine switch when copies alternate".

### M-2. The "second interrupt stream = that thread's wake-up" check holds for 1 kind of 8, and the thread's LP was never measured. NOTES.md ("Second interrupt stream")
I recomputed LP 0 + busiest other LP (LP0+O) for the three files.
- write_each_submitted (ops = submissions): LP0+O vs 2 x submissions: 58.7k/57.3k, 60.2k/58.0k (run 1); 50.7k/58.1k, 59.6k/61.6k (run 2);
  61.8k/67.0k, 58.5k/70.4k (run 3). Ratio 0.83 to 1.04. It never overshoots by more than 4%, and falls short by up to 17% (the rest is on other LPs).
- kernel_each_submitted: the formula "GPU interrupts ~ ops + wakes" gives 89.6k in run 1 (ops 59.7k + wakes 29.9k) but LP0+O is 61.3k. It fits only if
  you count per submission (1 + 1 = 2 per submission), not per op. So "GPU interrupts ~ ops" is wrong as a rule.
- copies_d2h_h2d, run 1: LP0+O = 32.9k, wakes alone are 28.5k, ops + wakes = 57.5k. Short by 43%. (Run 2: 47.0k vs 49.0k, run 3: 46.2k vs 55.6k.)
- Batched kinds (kernels_64, events, d2h_only) and round_trips: LP 0 has 40-58k interrupts per second whatever the op rate (13 x more ops, same
  interrupts). The relation "interrupts follow ops" does not hold there at all. They are not in the sum test.
What the numbers cannot show:
- The thread's LP is not recorded anywhere (the class-5 process list has no current-processor field). "Moves as the thread's LP does" is
  an inference from the interrupt counts alone.
- When the second stream is absent (run 1, LP 0 + LP 0's interrupts is already 2 per submission), the thread was presumably on LP 0, where a wake
  needs no IPI. So the interrupt on that LP is not an IPI. If a same-LP wake also shows up as an interrupt, "IPI" is the wrong word; if it does
  not, the second interrupt per submission is a second device interrupt that is steered to a varying LP. The data do not separate these.
- It can show "one extra interrupt per submission, which moves between LPs". It cannot show that it is that thread's wake.
Fix: write "about 2 interrupts per submission in write_each and kernel_each; where the second lands varies" and drop "IPI" unless the admin trace is run.

### M-3. "CPU 9-10 us per wake" matches one of three runs. NOTES.md; who_wakes.cpp:408
Thread 1660 cpu_pct / cs_per_s, in microseconds per wake:
- write_each: 5.7, 8.9 (run 1); 17.3, 20.6 (run 2); 17.0, 16.4 (run 3).
- kernel_each: 7.6 (run 1); 16.0 (run 2); 13.1 (run 3).
- copies d2h_h2d: 10.4, 9.9, 11.8.
So the range is 5.7 to 20.6 us. Two things to say: the time of a thread whose run is a few us long comes from the system's clock-tick sampling of
which thread was running, so the per-wake value is noisy; and the runs differ by 3 times for the same work. Fix: quote the range, or do not quote a per-wake CPU time.

### M-4. concur-check-4: the conclusion is supported as an observation, wider than the test for the explanation. NOTES.md; final-i.jsonl
Supported: same_context and same_context_high_priority, 6 cases x 2 x 3 reps = 36 rows, all "waited_for_stream1". I counted them: S2 - S1 is 50.02 ms
(kernel/spin cases) or 100.08 ms (hold), S3 - S1 is 50.00 / 100.06 ms, so S2 starts about 18 us after S3. The spin rows (no memory touched) match the
kernel rows. Second context: 25-41 ms (another context's turn), once -0.06 ms (ran before). Attributes: 31, 40 and 35 are the right ids
(CONCURRENT_KERNELS, ASYNC_ENGINE_COUNT, TCC_DRIVER); the file shows 1, 5, 0.
Limits:
1. The "hold" row already says it: S2 waits for 100 ms behind a stream WAIT, with no kernel on the GPU. That is an in-order queue shared by both streams in this
   context, not SM space and not memory. The spin rows add "not the host-memory reads"; they are not the strongest evidence.
2. Tested: S2 is one small stamp kernel, S1's X is one single-thread kernel, same process, CUDA_DEVICE_MAX_CONNECTIONS default. "Never ran side by side" is
   true for these. It does not show that large kernels from two streams cannot overlap (they could only if the queue were split, which the hold row
   argues against, but it is not tested with real kernels).
3. "WDDM, HAGS off": hags_hwschmode = 1 is the registry setting (1 = off, 2 = on). It is not the effective state. And the test does not separate "WDDM without
   HAGS" from "this driver version". Say "on this PC with this driver".
4. The second-context row at -0.058 ms (final-i line for rep 1, kernel_s1_flush_only) says S2 of another context ran before S1: the driver flushed it when the
   current context was switched back. It is worth one sentence (it is a case of "queued work is handed over by the context switch").
Probe causes I checked and ruled out: stream flags are 1 (non-blocking), so no legacy default stream; nothing is launched on stream 0 in the loop; CtxSetCurrent to the same
context is a no-op; S2's launch happens before stream 1's flush in the "together" cases and after the S1 stamp is seen in the "later" cases; the flush order is as the comments say.

### M-5. callback_ideal: "late at will" needs background load; one run each. NOTES.md; final-b-callback_ideal_*.jsonl
Numbers verified (cell_lps and tail_cell, 8,400 layers per cell):
| variant | quiet late on LP 14 | 24 light | 12 heavy | median token ms (quiet / 24 / 12h) |
| ideal 14 | 11 | 976 | 490 | 10.2 / 26.3 / 18.0 |
| ideal 15 | 6 | 1,190 | 240 | 9.8 / 28.0 / 13.5 |
| ideal 3 | 0 | 0 (8 late elsewhere) | 0 (42 late elsewhere) | 9.9 / 10.2 / 10.1 |
Slow tokens 7/77/155, 6/82/114, 0/3/32. All numbers in the author's text match. The read-back of the ideal LP is {14: 8400}, {15: 8400}, {3: 8400}, so the call worked on every layer.
In 24-light, 972 of 976 late starts at LP 14 are on layers where the callback itself ran on LP 14 (late_starts_on_cpu_layer_lp). That is strong: the late start is the callback on the worker's LP.
What the claim leaves out:
1. In the quiet cell the ideal LP does nothing: ideal 14 put the callback on LP 14 for 13 of 8,400 layers (mostly on LP 11, 1, 0). Under 24 light threads it was 1,112 of 8,400.
   The ideal LP is a hint that the scheduler follows when other LPs are busy. "At will" is only true with background load.
2. One run per cell, no repeats. 12-heavy gives 490 (ideal 14) and 240 (ideal 15): the size of the effect between runs is unknown.
3. The control (ideal 3) differs in two ways: it is not on a worker's core and it is on the main thread's core. A control on a free LP that is on no worker core would be cleaner.
   (Earlier runs with ideal 13 and 11 point the same way; they are in NOTES.)
4. It shows that the callback's placement is the cause of late starts, not why a normal-priority thread displaces a spinning worker (wake-up priority boost is the usual answer, not tested).
Fix: write "when other LPs are busy (24 light threads), setting the ideal LP to a worker's LP or its sibling makes that worker late about 12-14% of the time; one run each".

---------------------------------------------------------------------------------------------------

## MINOR

- m-1. who_wakes.cpp:141-173: the run-time checks are good for the stride and the pid field (every thread's pid at +0x28 equals its entry's: a wrong 0x100 or 0x50 would fail at the second thread of the first process with more than one thread; own thread found checks +0x30 for one thread only).
  They do not check KernelTime, UserTime, CreateTime, Priority, ContextSwitches, ThreadState, WaitReason. A wrong CreateTime would make every thread "new" (started_in_window true) and a wrong ContextSwitches would give nonsense, and nothing stops the run.
  Cheap extra checks: own thread's cs must be >= its earlier value and its priority in 0..31; creation time nonzero and below "now"; fewer than, say, 5% of threads "fresh"; `off + 0x100 < buf.size()` before reading. The results are plausible (priorities 8-23, bases 8-16), so the offsets are very likely right.
- m-2. who_wakes.cpp:300-302, 382-385: the "before" snapshot is taken before the PDH collect and before t0, and the "after" snapshot after the drain and the second PDH collect. The thread interval is a few ms longer than `el` (under 1% of 2 s). cs_per_s is a hair high. Also the sum `all_threads_cs_per_s` misses threads that ended in the window (stated in the comment at 395-396, not in the JSON name).
- m-3. who_wakes.cpp (poll_kernel_trips): `subs` counts the launches (3 per second), so cs_per_submission prints 214-224 for it. It means nothing; print 0 or drop it for that kind. Also the NOTES range "2.5-3.8 per batch of 64 kernels" is 2.5-3.9 (run 2: 3.93).
- m-4. who_wakes.cpp:108-119: only the fixed list, "probe" and "System" are printed (see CONFIRMED). The match is by image file name only, so a non-Windows program named like a list entry (for example `conhost.exe` copied somewhere) would print as that name. The risk is only that the label is wrong, not that a name leaks. "NVDisplay.Container" is the NVIDIA driver's service, not part of Windows (said in fix check 2).
- m-5. e15c_diag.cpp:2019-2021: LPs 14, 15 and 3 are written for this PC's topology (24 LPs, workers at 4, 6, ... 22, main at 2). On another machine they mean something else. The range check (2051) only stops LPs that do not exist. Print the topology facts next to the variant (worker LPs are printed; add "is a worker / is a sibling of a worker / is main's sibling").
- m-6. concur_check.cpp:118: `conns ? jstr(conns).c_str() : "null"` is fine (the temporary lives to the end of the printf statement). The `die` message at line 48 is not JSON-escaped, but every call passes a constant string. No change needed.

---------------------------------------------------------------------------------------------------

## CONFIRMED

### who_wakes.cpp
- a. Layout. Compared with phnt / Windows SDK from my knowledge: x64 SYSTEM_PROCESS_INFORMATION is 0x100 bytes; NextEntryOffset @0, NumberOfThreads @4, ImageName.Length @0x38, .Buffer @0x40, UniqueProcessId @0x50. The SYSTEM_THREAD_INFORMATION entries are 0x50 bytes each, directly after the process entry (class 5): KernelTime @0, UserTime @8, CreateTime @0x10, WaitTime @0x18, StartAddress @0x20, ClientId.UniqueProcess @0x28, .UniqueThread @0x30, Priority @0x38, BasePriority @0x3C, ContextSwitches @0x40, ThreadState @0x44, WaitReason @0x48. Every offset the code uses is right. The image name's Buffer points into the same buffer and is copied to a std::wstring before the buffer is reused. (See m-1 for how well a wrong layout would be caught.)
- b. Subtraction. `(uint32_t)(cs - c0)` handles wrap. A thread new in the window counts from 0 and is flagged `started_in_window`; an exited thread is not in `after`, so it is dropped (stated in the comment). The key is (pid, tid, creation time), so tid reuse is safe. cpu_pct = delta / 1e5 / el: the delta is in 100 ns units, so delta x 1e-7 s / el x 100 % = delta / 1e5 / el. Right. The sort is a strict weak order on doubles with no NaN. The growth loop on 0xC0000004 doubles or uses `need` + 1 MiB and ends; any other error `die`s before any GPU work is in flight (the before snapshot is before the loop; the after snapshot after the drain).
- c. Privacy. Printed process labels come only from category(): "probe" (pid equals this process), "System" (pid 4), a name that equals (case-insensitive) one of the 15 fixed Windows entries, or "other". The result files contain exactly: System 117, dwm 26, lsass 2, probe 272, other 185. Other programs appear only as "other" with a thread id and numbers. start_module is printed for the probe's own threads only (file name, no path). Interrupts and DPCs use processor numbers. die() prints a constant. No other printf prints a string from the process list.
- d. ops. kernels_64_batched_events counts 129 (64 kernels + 64 event records + 1 write) at line 342; the other kinds are as in fix check 2. cs_per_submission and all_threads_cs_per_s are computed as named (subs, `el`; `ops ? ... : 0` and `subs ? ... : 0` guard the division).
- e. The main numbers in the NOTES match the files: write_each 28,668 cs/s at 28,638 ops/s; 1.00-1.02 per submission for the simple kinds; 63.7-64.5 per batch for alternating copies; our own CUDA driver threads 0-9 cs/s ("nvcuda64.dll" 9, probe main 0-6). The same System thread (tid 1660) is the top thread in every active window in all three runs. See M-1 to M-3 for what is not supported.

### concur_check.cpp, kernels.cu spin_kernel
- Device attribute ids 31, 40, 35 are the right CU_DEVICE_ATTRIBUTE ids and the setup line prints concurrent_kernels 1, async_engine_count 5, tcc_driver 0.
- spin_kernel (kernels.cu:85-91): one thread, `ns` capped at 400,000,000 (the PTX has `min.u64 ..., 400000000` and a `globaltimer` loop; the volatile asm keeps the loop). The probe passes 50 ms. 400 ms is far below the 2 s Windows limit; the other 31 threads of the block return at once. Safe. A 50 ms kernel can make the desktop stutter for a moment; 36 rows is acceptable.
- Logic of the spin cases: stream 2's one-block stamp kernel needs one SM and no memory held by stream 1; stream 1's kernel uses one thread. The streams are non-blocking, S2 is queued before S1's flush in `spin_together`, and handed over 5 ms after S1 is seen in `spin_later`. The verdict thresholds (`s21 < handed + 1`, `s21 >= s31 - 1`) are right for the printed numbers, and "ran_before_stream1_started" is exactly `s21 < 0`. Nothing in the probe itself serialises the streams (see M-4).

### e15c_diag.cpp (callback_ideal)
- Only host_func cells: `confine_cb = m == HOST_FUNC && (confine_mask != 0 || cb_ideal >= 0)` (1321), reset after the cell (1341). SetThreadIdealProcessor is inside `if (s.confine_cb)` with `thread_local done_once`, so once per callback thread; failure `fatal`s. The call is before the `read_ideal` read, so layer 1 already reports the new ideal LP, and the result lines show {14: 8400} etc.
- Run-alone guard (2034-2037): any variant list with a comma that contains "confine_callback" or "callback_ideal_" is refused before any run. Part B is the last part, so nothing later is affected. Range check (2051): `cb_ideal >= n_lp` is fatal (-1 passes). The check comes after the variant line is printed, which is harmless.
- v11-to-v13 diff: besides the v12 changes reviewed in fix check 2, the only changes are the cb_ideal field, the confine_cb condition, the variant table, the guard and the range check, and the version string "e15c-diag-13". Nothing else changed.

---------------------------------------------------------------------------------------------------

## Suggested order
1. M-2 and M-1: reword the "second stream" and "once per hand-over" sentences before the write-up quotes them.
2. M-3: quote a range or drop the per-wake CPU time.
3. M-5, M-4: add the "needs background load, one run" and "this PC, this driver" qualifiers.
4. m-1 (extra sanity checks), m-3 (poll kernel's cs_per_submission).
