# E15c-diag results check (notebook entry)

Checker: Claude Sonnet, fresh; did not write the text or the code; read the result files

Read: docs/LAB-NOTEBOOK.md lines 547-987 and the forward pointers in the E15c section, results/E15c-diag/final-*.jsonl and NOTES.md, tools/e15c_diag_tables.py output, fix check 3, and the two Microsoft Learn pages (fetched live). I ran no probe. I ran only read-only Python on the result files.

Count: WRONG 2, MISLEADING 9, MINOR 8, CONFIRMED 24.

## WRONG

W1. Line 660, callback-ideal table, row "3 (no worker on that core)". The cells "0, 3, 10.2 ms" and "0, 32, 10.1 ms" sit under the heading "late starts on LP 14". The file says 2 late starts on LP 14 (24 light) and 3 (12 heavy). The 0 is "late starts on the callback's own LP (LP 3)". The conclusion holds. Fix: heading "late starts on the callback's LP", or show 2 and 3 for LP 14.

W2. Privacy. results/E15c-diag/NOTES.md:3 named a background program as stopped (the name is redacted here by the author, for the same reason). That names another program on the owner's PC. The repo is public. Fix: "background programs stopped" (and check the git history of that file).

## MISLEADING

M1. Line 691, Result 2 heading: "each completed operation raises one". The entry's own Part A2 says 1.03 per operation only when operations complete one at a time. Queued 64 at a time it is 0.11 to 0.26. who_wakes: 180k trips/s gave 2.9k wakes/s. Fix: "each separate piece of work sent to the GPU raises one". The same wording is in alexandria (see that check).

M2. Line 752, Result 3 heading: "Cause: each change of GPU engine goes through the CPU". The text says "Not shown: that the GPU's wait is that thread's time". Shown: the System thread runs once per copy when copies alternate, and the cost per change is 30 to 42 us. Fix: "Likely cause". The forward pointer at line 397 ("the switching, which goes through a CPU thread") has the same problem.

M3. Line 799, Result 4 heading: "Cause: a thread wake-up per layer". The data show where the time sits (`signal` 34.9 vs 2.6 us). No test separates "waking the callback thread" from other driver work on that path. Fix: "Where the time goes: ..." or "Likely cause".

M4. Line 568: "Every number below comes from the last pass (`final-*` files)". The first row of the callback table (line 648: ideal 15, 769 of 773, 37/65/28/145) comes from a first batch whose files were deleted. It is only in NOTES.md (lines 263, 290). The row is labelled "superseded", but the sentence is not true. Fix: say "except one row from a superseded batch, kept only in NOTES.md".

M5. Line 827, Part E table, P5 row: "5.6 to 5.9 us (after about 3 s of nothing but round trips)". The P5 5.6-5.9 us numbers are not in final-e. They are LP 2 from idle in final-h-idle, and P5 is there from the first 200 ms slice. In final-e, "from idle" stayed in P8 for all 5 s (50 slices, 8.7 us), and P5 appears only in the LP 0 run (25.5 us, at 2.7 s). So two from-idle runs differ (P8 for 5 s vs P5 at once), and this is neither stated nor on the "Still open" list. E15c's "5.8 from idle" matches the P5 row, not the P8 row, so "This explains E15c's 5.8" (line 830) is only half supported. Fix: cite final-h-idle for P5, drop "after about 3 s", and add the P8-vs-P5 difference to "Still open".

M6. Line 826: "Memory clock and PCIe link speed matter here". The P3 state in final-e (memory 5,001 MHz, gen 4, 13 slices) gives 4.1 us against 4.0 us at 10,251 MHz. So halving the memory clock costs about 0.1 us. The effect follows the link generation (4: 4.0; 2: 5.6-5.9; 1: 8.7). Memory clock and link speed change together with the P-state, so they cannot be told apart. Fix: "The PCIe link generation (or something that changes with it) sets it; memory clock alone does not".

M7. Lines 678-685, boost explanation. "Why ...: Windows raises a thread's priority ..." reads as the answer. The next sentences hedge ("fits, but the boost itself was not measured"). Also "0 late starts on the callback's LP in all five high-priority host_func cells" is weak support. Four of those five cells had ideal LP 3 (no worker near), where the normal-priority cells also had none. Only the quiet pair (ideal 22: 19 late starts at normal priority, 0 at highest) is a real contrast. High priority was never tested with ideal LP 14 or 15. Fix: "Probably because of ..." and say the contrast is one cell.

M8. Line 606, Result 1 heading "pushed off". The detector measures "off the CPU" (Limits line 913 says it is not proof of being pushed off, and may include interrupt time). The priority test and callback_ideal are the real evidence. Also the 276 "spread over layers" tokens (15%) have no single cause. Fix: add "(276 of 1,877 are spread over layers and name no thread)" next to the heading.

M9. Lines 891-892 (advice 5) and the Result 3 chain table. Advice 5 says prefetching "on another stream" will not overlap. The entry's own list says copy-engine copies in stream 2 are untested, and a prefetch is a copy. It is hedged ("unless HAGS or a copy engine changes that"), but the first sentence is stated as fact. Fix: "did not overlap for tiny kernels and stamps; copies untested".

## MINOR

m1. Line 715: "LP 0 at its idle interrupt rate (716 to 1,555/s)". In the six poll runs LP 0 had 277 to 1,555 per s. The 716 is the LP 2 run. Fix: "277 to 1,555".
m2. Line 710: "41,000 to 57,000/s". who_wakes shows up to 58,286. Line near "58,000" in the second-stream bullet differs. Use one range.
m3. Line 775: "63.7 per batch of 64". Three runs gave 63.7, 64.1, 64.5. Fix: "63.7 to 64.5".
m4. Line 601: "background CPU was 2 to 6%". The final files show 0.85 to 8.75% (start and end readings). Fix the range.
m5. Line 816: callback "often runs on LP 0: 5,589 of 10,500 in one quiet cell". In the same quiet run the other cells gave 3,034 and 30. Say "between 30 and 5,589 of 10,500".
m6. Line 795: "That matches E15c's 0.7 to 1.4 ms". 749 us matches the low end only.
m7. Line 670: ideal LP is "a hint". The page says "a useful hint to the scheduler". "a hint" is not contiguous. Fix the quote marks or quote the full phrase.
m8. Line 634: "did not lose time". Measured: wake-ups per second, not time. Also three NVML runs all got ideal LP 11, so "set per process run" is seen in 6 runs with repeats; it is not a random draw.

Also (omission): concur_check second-context rows include 3 of 36 at -0.06 ms (ran before stream 1 started). The 25.5 to 40.7 ms range excludes them. Say so in one sentence. "a time slice" is an interpretation.

## CONFIRMED

- Slow-token cause table: all rows recomputed from final-b-*.jsonl tail_cell lines. 1,372 / 170 / 276 / 28 / 12 (11+1) / 19 (10+5+3+1). Total 1,877 and 1,877 slow tokens. 
- 5,746 late starts over 1 ms, all "worker off CPU", dispatcher 0, neither 0.
- High priority vs normal table (all 8 rows) and wake-up rates (5,089/5,087; 15,754/15,813; 95; 189).
- Callback-ideal table except W1: 7/6/0 quiet, 976/1,190, 77/82/3, 490/240, 155/114/32, medians 10.2/9.8/9.9, 26.3/28.0/10.2, 18.0/13.5/10.1. The 972 of 976 and 13 of 8,400 are right.
- Host_func run table: 15 of 500, 19 of 21 on LP 20, 238 to 418 on LP 8, 124 to 181, 0/3/4/21. Confine 0/0/4/6/22, none on a callback LP. NVML numbers (146/181, 160/137, 181/124; 29/35, 30/41, 28/21).
- Part A table, 1.03 interrupts per op (A2), 0.11 to 0.26, query spin 0; per-LP counters do show LP 0 as where the interrupts and DPCs are counted (LP 0 40-58k/s, interrupt time 50-80%, other LPs mostly under 3k, except the second stream noted in the entry). This supports "on LP 0". The lp0_poll test (2.0 us on LP 0, LP 0 at idle rate) is a real intervention.
- who_wakes: System thread 1660, priority 16, in all three runs; 1.00-1.03; 2.5-3.9 (2.5, 3.9, 3.2 / 3.4, 3.7, 3.2); 0.98-0.99 per copy; 2.9k/s for 180k trips; our other threads at most 10/s; per-wake CPU 5.7-20.6 us ("6 to 21"). Second-stream ratio 0.83 to 1.04 (recomputed: 1.025, 1.038, 0.872, 0.968, 0.922, 0.830).
- Part C table (all rows), 112.2 vs 114.4 us. Enqueue costs 0.5/0.9/1.3-1.4 and the five layer rows; 749 us per token; 6.5 to 10 us per change (13/2 and 30.7/3).
- Result 4 phase medians (quiet base) and 21 x 21.8 = 0.46 ms; 0.46 ms is inside E15c's 0.34-1.2 ms.
- Part E P2 4.0-4.1 at 2,490 and 2,805 MHz; P8 8.7 us. H-idle 17.9 to 23.8 us, P5 23.4-23.7.
- concur_check: 36 of 36 same-context in final-i, and 36 of 36 again in final-i-eager; second-context 25.5 to 40.7 ms (25.457, 40.684). Part F: 155 to 207 ms, 189 to 201 us. Part G: 4.3/9.3, 0.38/0.54, 0.20/0.30, 0 or 1 slow of 300. H other_work: 300 ms, 29.6/63.5 ms.
- Priority Boosts quote is word for word on the live page: "When the wait conditions for a blocked thread are satisfied, the scheduler boosts the priority of the thread". The page gives no size, as the entry says. (The page's example is disk or keyboard I/O, and the boost decays one level per time slice.)
- Fix check 3's five MISLEADING items were taken: "once per piece of work sent to the GPU", second interrupt stream back to "not explained", CPU per wake 6 to 21 us, stream result as observation with its limits, ideal-LP limits (one run each, control differs in two ways, effect small on a quiet PC). Fix check counts (4/14, 2, 0/7, 0/5) match the review files.
- Privacy of result files: who_wakes labels are only probe, System, other, dwm, lsass (Windows' own); no user names, paths or e-mail in results/E15c-diag (grep for "Users", "@"). start_module values: ntdll.dll, nvcuda64.dll, who_wakes.exe. Only W2 is a leak.
- Limits section and "Still open" are mostly complete. Add: the P8-vs-P5 from-idle difference (M5) and that the first-batch rows have no raw files (M4).
