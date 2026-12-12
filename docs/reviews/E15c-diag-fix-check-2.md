# E15c-diag fix check 2 (e15c-diag-11 to e15c-diag-12, concur-check-3, lp0-poll-5, plus enqueue_cost and who_wakes)

Reviewer: Claude Sonnet, fresh, read only; did not write this code; ran nothing

Files read: bench/e15c_diag.cpp (v12, 2105 lines), the v11-to-v12 diff, bench/kernels.cu (diff and PTX spot check),
bench/concur_check.cpp, bench/lp0_poll.cpp, bench/enqueue_cost.cpp, bench/who_wakes.cpp, bench/probe_common.h diff,
tools/e15c_diag_tables.py, tools/e15c_diag_summary.py, the last two sections of results/E15c-diag/NOTES.md,
the fix check. Line numbers are for the current files. The build/*.exe files are newer than all sources.

Count: WRONG 0, MISLEADING 7, MINOR 10, CONFIRMED 17.

---------------------------------------------------------------------------------------------------

## WRONG

None found. Both earlier WRONG items (X1, X2) are fixed (see below). I found no safety hole in the new code.

---------------------------------------------------------------------------------------------------

## MISLEADING

### M-1. driver_sync: "gpu_side" is still given when the main thread was paused while launching. e15c_diag.cpp:1146-1149, 1152-1170
The new `launch_off` is used for `up`, `up_gpu` and `end`. It is not used for `gpu` (P_GPU) or `gpu_down` (P_GDOWN).
In driver_sync the main thread launches the next layer's GPU kernel (`gpu_layer(l+1)`) and the d2h copy (`to_host(l+1)`)
after the CPU layer and the `from_host(l)` launch. A pause of the main thread in those launches delays the kernel's
stamp, so it lands in `gpu` = (kernel done at l+1) - (resume stamp at l), or in `gpu_down`. The code names that
"gpu_side".
Failing scenario: a 5 ms preemption of the main thread between `from_host(l)` and `gpu_layer(l+1)`. Worst phase is `gpu`,
cause "gpu_side", but `L[l].launch_off` is 5 ms.
Fix: in DRIVER_SYNC, for P_GPU/P_GDOWN of layer j use `L[j-1].launch_off` (for j = 0 use nothing). Else say in the
write-up that in driver_sync "gpu_side" includes the launch calls.

### M-2. `launch_off` span is longer than the phase it explains. e15c_diag.cpp:916-920
For layer l it covers cpu_end(l) -> just before the sync of layer l+1. That is three launch calls: `from_host(l)`,
`gpu_layer(l+1)`, `to_host(l+1)`. For `up` (zero copy) only `from_host(l)` is inside the phase. For `up_gpu` the first two are.
A pause in `to_host(l+1)` makes `launch_off > h` but shows up in `down`/`signal` of the next layer, not in `up`.
So a false "main_thread_off_cpu_while_launching" is possible, at a rate of about one third of such pauses.
Also `r.cpu_end` and `r.cpu_end_cpu` are two separate reads (828-829): the second read follows the first by one
`QueryThreadCycleTime` (about 0.1-0.3 us), so `launch_off` is biased up by that. Negligible.
The span for the last layer (1,6 us launch of `from_host(20)` only, then sync) is right, and `cpu_end_cpu` is read on the
right thread (cpu_layer runs inline on the main thread in driver_sync; the launch_off code is only in that branch).
CONFIRMED for the span's start and end points; MISLEADING only for the width as above. Fix: say "up to three launch calls" in the notes.

### M-3. confine_callback: the "free" LPs are SMT siblings of the workers (and LP 23 is in the mask). e15c_diag.cpp:2038-2048
Mask = every LP except core 0's, the main LP and the worker LPs. Workers are the first LP of every other core, so the
mask is exactly the sibling LPs of the workers (odd LPs 3..23, minus main's). The callback thread is also the
dispatcher: it runs `Pool::run` (a spinning wait) on a sibling of a spinning worker. Two spinning threads on one core
slow both, so the intervention trades "callback thread lands on a worker LP and preempts it" for "callback thread
shares a core with a worker". The comment "LPs none of our threads use" is true for LPs, not for cores.
Also LP 23 (GPU-noise thread, `--gpu-noise`) and the unpinned CPU noise threads can be in the mask, so with noise on, the
comment is false. Fix: say so in the write-up; if you want a clean test, use a variant with fewer workers (the callback
thread gets whole cores) or run it without noise only.

### M-4. concur_check "kernel_s1_flush_only": a "not run" answer proves nothing about hand-over. concur_check.cpp:155-165
`s2_ran_with_s1_flush = 1` proves S2 was handed over with stream 1's flush and ran beside X. `= 0` means "S2 did not run
within 5 ms". That is also what happens if S2 WAS handed over but the GPU serialises it behind X (the same-context
behaviour seen in the hold and kernel_later columns). So `0` cannot tell "not handed over" from "handed over, then queued
behind X". Only "kernel_together" can tell: if S2 runs at once there, then `0` here means "not handed over". If S2 also
waits there, the flush-only test cannot answer its question.
The second-context rows are trivially `0` (stream 1's flush cannot hand over another context's queue); they carry no information.
Fix: state this reading rule in NOTES.md, and skip or label the second_context flush-only rows.

### M-5. e15c_diag_tables.py prints zeros for copy-engine cells. tools/e15c_diag_tables.py:92-96
The phase line prints start / signal / cpu / up / gpu / end. For copy-engine cells (`ce`, driver_sync and mailbox) the
probe has no gpu_down/resume stamps, so the time is in `down`, `up_gpu`: `signal`, `up` and `gpu` medians are 0 and
`signal + up` is 0. A reader sees a row of zeros. Fix: print `down` and `up_gpu` too, or only for rows where they are non-zero.

### M-6. who_wakes: ops for "kernels_64_batched_events" are undercounted. who_wakes.cpp:272-282
The batch holds 64 kernels + 64 event records + 1 write = 129 queued operations, but `ops += 65`. `ops_per_s` and
`cs_per_op` are therefore 2x too high (op = queue operation) for that kind only. If "op" means "kernel" then it is right, but
then the printed number cannot be compared with the other kinds' meaning. Fix: `ops += k == "..._events" ? 129 : 65` or say
what an op is in the header.

### M-7. enqueue_cost: the claim "each engine switch costs the CPU ~7-10 us to queue". NOTES.md j-1/j-2 (the probe itself prints only numbers)
What the data supports (from the NOTES numbers):
- one call kind in a row costs 0.55-1.4 us, so the call itself is cheap;
- kernel->kernel->kernel layers (no copy-engine op) cost 4.2 us, and the zero-copy mailbox layer (kernels + memops) 5.2 us, so
  changing the kind of op among kernels and memops costs nothing much;
- layers that alternate kernel and memcpy cost 16.0 (2 changes), 17.2 (2), 34.1 (3), 36.0 (3) us. Subtracting the
  one-kind costs, that is 6.9, 7.0, 10.3, 10.6 us per change. "7-10" is a fair summary, but it is not constant: the 3-change
  layers cost more per change than the 2-change ones.
What it cannot show:
1. It times whole layers, not single calls. It cannot say WHICH call pays (the memcpy after a kernel, or the kernel after a memcpy).
2. "Engine switch" is assumed. d2h -> h2d is counted as a switch (3 per layer in `kernel_d2h_h2d`); whether d2h and h2d use
   different engines here is not measured. The mechanism "the driver closes one batch per engine" is a guess.
3. It cannot separate "switch" from "a memcpy call is dearer when its neighbour is a kernel" (a dependency/fence insert), or from
   driver auto-submit during a long batch (a kernel-mode submit costs about this much, and the GPU then finishes work while the CPU is
   still queuing, with interrupts and driver-lock contention on the queuing thread). The text says "(inference: ...)" which is fair; a reader
   of the table alone could take it as measured.
Cheap tests that would separate them: time each call inside the mixed layer separately; run the same sequences under stream capture
(graph building submits nothing); run a kernel + d2h pair with a memop between them.
The CPU cost "0.7 ms for a copy-engine token" is matched (36.0 x 21 = 756 us). That part is CONFIRMED.

---------------------------------------------------------------------------------------------------

## MINOR

- m-1. e15c_diag Y1: `lex[layer]` sums ALL phase excesses of the layer including negative ones, and share is not clamped. It can
  understate (a below-median phase in the same layer subtracts) or exceed 1. The rule is still an honest "worst layer", fine.
  Phases are filed by the layer index used in `phases()`: `gpu` goes to l+1, `up_gpu` to l. An event spanning `up` of layer l and
  `gpu_down` of layer l+1 is still split over two layers. The name says layers; correct.
- m-2. who_wakes.cpp:105, 346-347: `(DWORD)pid` where `pid` is -1.0 (counter missing) is a negative double to unsigned cast, undefined
  behaviour. The value will not equal the probe's pid in practice, so the category falls to the name check. Use `pid >= 0 &&`.
- m-3. who_wakes.cpp:93-96: the `#k` de-duplication counts only items with CStatus 0. If one counter drops an item (new thread, status
  NEW_DATA) and another keeps it, repeated names get different "#k" in the two arrays and the join (cs vs pid vs tid) mismatches. It only matters
  if instance names repeat at all; thread instance names are normally unique ("proc#n/idx"). Counting before the filter is safer.
- m-4. who_wakes.cpp:87, 90: if the thread count grows between the size query and the data call, `get` returns PDH_MORE_DATA again and the
  function returns an EMPTY map without a message. An empty `cs` prints an empty top list. Check `count` and print an error when the map is empty.
- m-5. who_wakes: the 2 PDH collects of ~4,000 threads x 6 counters take tens of ms on LP 4 (the first before `t0`, the second before the unpin). The
  rate interval is a few percent longer than `el`; `cs_per_op` is a few percent off. Note only.
- m-6. enqueue_cost.cpp:69-82, 113-140: the timed loops compare `std::string kind` to literals on every call (up to 6 compares, tens of ns each,
  about 2-4% of the 0.55 us write_value call; negligible for the per-layer numbers). Use an enum chosen before the loop.
- m-7. enqueue_cost.cpp:46: `pin_to(2)` result is not checked (n6 in the last check, not applied here). `std::exit(3)` in `drain` (53, 57) is
  harmless (nothing waits on the host). The kind named `d2h_kernel_same_engine_check` actually has 2 changes per layer; the name suggests 0 or 1.
- m-8. e15c_diag.cpp:1331: `toks[k].sm_mhz = mhz` is set after the NVML call of the SAME iteration, so a token at k % 25 == 0 carries a reading taken
  AFTER it (fresher than the others, which carry an older one). Fine; the field is named `sm_mhz_last`. The slow_token line still prints `sm_mhz`.
- m-9. tools/e15c_diag_summary.py: the new `confine` row (mask) and `cell_lps.cpu_layer_thread_priority_counts` and `layer_launch_off_cpu_us` are not printed
  (tables.py prints the priority counts). The `confine` test falls through silently. Print it.
- m-10. tools/e15c_diag_tables.py: the notebook says "every number is printed here", but concur_check, enqueue_cost and who_wakes results (i, j, k) have no
  table. Either add them or change the docstring.

---------------------------------------------------------------------------------------------------

## CONFIRMED

### e15c_diag.cpp, the claimed fixes
- Y1 per-layer share (1112-1131): `lex[x.l]` is filled in the same loop as `ex[x.p]`; `lex[worst->l] / (total - med)` guarded by `worst` and
  `total > med`. Right (see m-1 for caveats). `x.l` is 0..20 so no out-of-range.
- n1 (2080): `gnoise.failed` is checked after each cell. Right. n2 (2063-2066): checked at start after 50 ms (late check remains). Right.
- n3 (1170): `worst && share < 0.5`. Right. n5 (600): `lp_list.size() > 64` guard; `d[64], c[64]` are safe. Right.
- n8 (1331): `toks[k+1].after_nvml = true` is set for the token that FOLLOWS the NVML call, i.e. the first token whose start follows it.
  Right; the call is outside every token's span, so the flag marks a possible side effect, which is what it should do. The flag is printed in `tok` and `slow_token`.
- n9 (1045, 1054): GPU-only phases are now `(int64_t)(a - b) / 1000.0`; both stamps are non-zero in those branches. Right.
- m9 (1543): `trips.reserve(1 << 16)` is placed before `s0`, so the allocation is outside the timed slice. 100 ms at 4-20 us per trip is 5k-25k trips; fits.
- Clock timestamps `cpu_end_cpu` (828): taken on the thread that ran `cpu_layer`. Right.

### confine_callback (task 1a)
- It can never touch the main thread: `confine_cb = m == HOST_FUNC && confine_mask != 0` (1318). `cpu_layer` is called on the main thread only from
  `mailbox_cpu` (876) and the driver_sync branch (922), in cells where `confine_cb` is false. In a host_func cell nothing calls `cpu_layer` on main. `confine_cb` is reset
  at 1338 after the last token has finished (the token ends on the `flag` the callback sets), so no callback can still be running.
- `thread_local bool confined` gives one `SetThreadAffinityMask` per callback thread; a new driver thread would also be confined. Failure is `fatal`, which `_Exit`s. Right.
- The first call happens in the warm tokens (10, erased at 1346), so the affinity change does not enter the data. But `r.lp` is read before the change, in the same
  warm layer only.
- Mask: `lp < 64` and `n_lp`; excludes main_lp, `w` (this variant's workers) and core 0's LPs. For the 24-LP machine: odd LPs 3..23 except main's. A mask of 0 is `fatal`. Right (see M-3 for the meaning).
- "Alone" guard (2025): substring test + `!= "confine_callback"` rejects "confine_callback,base" and "base,confine_callback" before any run. The affinity of the
  driver thread stays for the process, so nothing after the variant is affected; Part B is the last part, only `background_cpu("end")` follows. Right.
- Race: `confine_cb` is a plain bool, written by main before the first `LaunchHostFunc` and read by the callback thread; the driver's launch is the synchronisation. Fine in practice.
- `prio` (775-786, 1215-1218): `GetThreadPriority` default -99 is used only if not read; counted for host_func cells only. Failure value 0x7FFFFFFF would be counted as such. Fine.

### kernels.cu poll_kernel (task 2): X1 fixed. CONFIRMED
At the top of every trip: `*stop || gpu_now - start > 400 ms` -> write trips, fence, return. The inner wait also checks stop, 50 ms and 400 ms on every spin.
With `done` pre-satisfied by release_all (0x7FFFFFFF) the inner loop breaks at once, writes the flag and returns to the top, where `stop` (set first by release_all) ends it.
So the kernel cannot outlive a set `stop` by more than one trip, nor 400 ms by more than one trip. The PTX (kernels.ptx 382-431) has the `stop` load and the 400000000 compare in the
loop head, and kernels.ptx / kernels_ptx.h are newer than kernels.cu. The probes use runs of at most 300 ms (lp0_poll 300 ms per run, who_wakes 300 ms), under the 400 ms limit.

### concur_check.cpp (task 3): X2 fixed. CONFIRMED apart from M-4
- `kernel_together`: stream 1's four ops and S2 (`launch_s2(sd, false)`, no flush) are queued; then `StreamQuery(s1)` and, right after, `flush_s2(sd)` (which switches to S2's
  context for the second-context case and back). Back to back, as the comment says. S2 is no longer handed over first.
- Verdicts: `handed = sub < 0 ? 0 : sub/1000` is 0 for kernel_together, so "ran_at_once" means S2 within 1 ms of S1's stamp. Fine. In flush_only `sub` is set to the time of the own flush (5 ms).
- Safety: S1 200 ms, flag 500 ms, S2 500 ms, S3 1 ms (S3 already written once the flag is seen), drains 500 ms; all < 2 s. `die` and `atexit` call release_all (stop first, then done); with the kernel fix this ends the poll kernel. The `hold` release is 100 ms. Poll kernel 50 ms without an answer ends it.
- Second context: all three launches and flushes switch the current context and restore it; the drain resets the context at the end of each case. Right.
- Each case flushes S2 (flush_only flushes at +5 ms), so the stream-2 drain cannot hang.

### lp0_poll.cpp (task 4). CONFIRMED
All `pin_to` calls go through `pin()` (43-45), which `die`s on failure; `die()` ends with `std::_Exit(3)`; the probe string is `lp0-poll-5` (100). `release_all` order stop-then-done is
now safe with the kernel. `g_box[48] < i` check (204): the kernel's count is at least the CPU's; with the new top check it still writes the trips on stop. (`CK()` still uses `exit(2)`: not changed.)

### who_wakes.cpp privacy and safety (task 5). CONFIRMED
- Privacy: the only strings that reach a printf from the counters are `category()` results: "probe" (the pid from the "ID Process" counter equals this process), a name from the fixed
  Windows list (matched exactly on the part before "/" with "#k" removed), or "other". Thread ids and rates of other programs are printed without a name. `start_module` is printed only for
  the probe's own threads (file name only, no path). Interrupts and DPCs are keyed by processor instance names ("0,3"). `die()` prints constant strings. The exact-match design fails safe:
  a name in another case gives "other". "NVDisplay.Container" is a driver service, not a Windows one; it is the only entry that is not strictly part of Windows. Your call.
- PDH use: wildcard counters added with `PdhAddEnglishCounterW`; two `collect` calls per window (before `t0`, after the drain), so the rate counters are the delta of those two; CStatus != 0 items (new data) are dropped;
  `PDH_MORE_DATA` 0x800007D2 is right; per-counter instance names are joined by name (see m-3). Right.
- Safety: wait deadlines 100 ms (flag), 1 s (drain), 200 ms (poll answer); poll kernel stops by `g_box[32]` at 300 ms and by the kernel's own limit; round-trip batches are all satisfied before the drain; atexit,
  console handler and `die` call `release_all`. Pin is checked. The unpin result is not (harmless).
- Ops/submissions per kind: idle 0/0 (guarded: `ops ? ... : 0`); round_trips 64 per batch / 1 submission; write_each 1/1; kernel_each 2/1; kernels_64 65/1; copies 65/1; poll trips/launches. Right apart from M-6.
- `own_thread_modules`: `ThreadQuerySetWin32StartAddress` = 9 is right; `GetModuleHandleExA(FROM_ADDRESS|UNCHANGED_REFCOUNT)` is right; threads that ended before the snapshot show "?".

### enqueue_cost.cpp (task 5). CONFIRMED apart from M-7, m-6, m-7
- The timed part is only the queuing calls (and the loop control and the `kind` compare); the flush (`StreamQuery`) and the drain are after `el`. Reps 0-1 (single kinds) and 0-2 (layers) are dropped as warm-up. The first and last kinds repeat for drift.
- Stream waits: `b[16] = 0x7FFFFFFF` is written before the mixed sequences; `ddone = dbox + 64` is `b[16]` (16 x 4 = 64 bytes) and `dflag = dbox` is `b[0]`; wait flag 0 is GEQ, and `(l+1) <= 0x7FFFFFFF`,
  so every wait is satisfied and the GPU never blocks. The single-kind `write_value` writes only to byte 0. Right.
- Kernel arguments: `tiny_kernel(p)`, `copy_kernel(src, dst, n=512)` (512 x 16 B = 8 KiB); the `adown`/`aup` argument order matches the kernel signature. Right.

### tools/ keys (task 6). CONFIRMED
Keys read by e15c_diag_tables.py and e15c_diag_summary.py all exist in the current probe output: `worst_layer_share`, `worst_phase_cause`, `layer_cpu_thread_off_cpu_us`, `layer_dispatcher_post_us`,
`after_nvml` (tok and slow_token), `sm_mhz_last` (tok; not read by either script), `sm_mhz` (slow_token; the summary uses it), `cpu_layer_thread_priority_counts` (read with `.get`), `nvml_every`, `nvml_call_median_us`,
`clock_drift_ppm`, `clock_offset_err_us`, `stamps_missing_tokens`, the phase names (`start`, `signal`, `cpu`, `up`, `gpu`, `end`), the counter names (`interrupts_per_s`, `interrupt_time_pct`, `dpcs_queued_per_s`), and the
lp0_poll rows (`lp0_poll`, `idle_trace`, `other_work`). Both scripts skip a truncated last line. The summary script moves `cell_off_cpu`/`cell_lps` after their `tail_cell`.

---------------------------------------------------------------------------------------------------

## Suggested order
1. M-1 (one-line change per phase) or a sentence in the write-up, before quoting driver_sync causes.
2. M-4: write the reading rule next to the concur-check-3 results; do not claim "stream 1's flush does not hand over stream 2" from `0` unless kernel_together shows S2 running at once.
3. M-6 (one number), M-5 (print `down`, `up_gpu`).
4. Write M-3 and M-7 as caveats where the results are quoted.
