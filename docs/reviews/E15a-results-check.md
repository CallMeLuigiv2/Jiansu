Check of the E15a notebook entry and probe version e15a-2, by a second model (Sonnet) that did not write them.

I read the notebook section E15a, the three raw files, bench/e15a.cpp, bench/kernels.cu, the earlier review, and the "First speed ceiling" section of Alexandria's R05-bytes-per-token.md. I recomputed every number with small Python scripts over the JSONL files. I built and ran nothing.

Short verdict: almost all table numbers match the raw data. A few small numbers are wrong. Several sentences claim more than the data shows. The "main finding" is supported as a measurement, but its cause is not proven. The hand-off estimate is derived, not measured. Nothing private is in the data or the notebook.

Tags: WRONG = a number or claim is false. OVERCLAIM = goes further than the data. BUG = code. PRIVACY. NIT.

## 1. Numbers checked against the raw files

### WRONG

**W1. Launch throughput.** The notebook says "2.2, 2.5, 2.0 us". The raw medians are 2.1476, 2.4458 and 2.0062. Correct values: 2.1, 2.4, 2.0.

**W2. "Letting the waiting thread sleep costs about 30 to 40 us more per wait."** Blocking minus spin, per run:
- launch_and_wait: 27.2, 30.7, 30.1 us.
- handoff: 37.2, 54.6, 38.0 us.
The true range is 27 to 55 us. Run 2's spin hand-off (99.8 us) was low, which makes its gap 55 us.

**W3. "46 to 51 degrees C" for every GPU test.** The gpu_state lines inside the tests show 45 to 51 (45 appears in run 1 after_pcie and after_contention). Before the warm-up the card was at 42 to 44. Correct: 45 to 51.

**W4. "Threads inside one L3 group reach 46 to 48 GB/s (at 2 to 3 threads)."** The medians at 2 and 3 threads in one group are 46.3, 46.7, 47.0, 47.8 (run 1), 43.4, 46.0, 47.8, 48.5 (run 2), 45.6, 47.3, 48.1, 48.1 (run 3). Range: 43.4 to 48.5. Run 2's group 0 at 2 threads (43.4) is outside the stated range.

**W5. "GPU to CPU runs at the same speed as CPU to GPU."** True for pinned memory (26.2 vs 26.3 at 256 MiB). False for pageable memory. At 12 MiB the wall rates are 13.5 GB/s up and 10.4 GB/s down (median of three). At 64 MiB: 11.2 up, 10.0 to 11.1 down. At 8 KiB: 27 to 30 us up, 48 to 55 us down. The table shows only the up direction for pageable memory, so this hides the difference. Add "for pinned memory".

**W6. "21 passes per RAM row instead of 9."** True for all rows except the single-core rows, which use 11 passes (`run("one_core", ..., 11)`, line 529). The contention rows use 21.

**W7. "The single-core test now runs on every core, with the core of logical processor 0 last in the thread order."** The single-core loop walks `g_cores` in Windows order, so LP 0 is FIRST (the first row in all three runs is `[0]`). Only the spread list (`g_spread`) and the L3 group lists have LP 0 rotated to the end (lines 379-383). The sentence is only right for the multi-thread rows. The single-core data are still valid, because the main thread is parked on another core.

### Checked and correct

- CPU table: all 18 cells and the 6-in-one-group cells match (run 1 group 1 = 43.53, correct as 43.5).
- Single-core range 30.9 to 35.9: correct (min 30.85, max 35.87 over 36 medians). "About 33" is correct.
- 50 GB/s = 87% of 57.6: correct (86.8%).
- GPU read 475.3, 475.3, 475.2 and d2d 449.5 x3: correct. 96.6% of 492 and 94.3% of 504: correct (492.05 and 504.05).
- PCIe table (medians of the three runs): every cell matches, including 62.7 us / 25.1 GB/s, 88 us / 17.8, 481 us / 26.2, 527 us / 23.9, 929 us / 13.5, and 26.3 / 26.2 / 11.4 at 256 MiB. 26.3/31.5 = 83%: correct. 25 minus 3.3 = about 22 us: correct.
- Contention table and sums (50.5, 51.4, 51.2): correct.
- Hand-off table: correct apart from W1 and W2. (158.5 rounds to 159, 28.5 to 29: fine.)
- Background load 6 to 12% start, 6 to 11% end: correct (12.45, 12.22, 6.47 and 10.54, 5.87, 5.79).
- Ceiling table: 5.6 ms (5.63), 5.3 ms (5.35), 11.0 ms (10.98), 91 tok/s, 5.6 ms and 178 tok/s: correct. The R05 column matches R05 (5.3, 4.9, 10.2, 98, 5.3, 190). The inputs 2,550 MiB and 255 MiB, and "44 tok/s with drafting", match R05.
- Hand-off share: 21 x 50 = 1.05 ms, 21 x 120 = 2.52 ms, 9.5% and 22.9% of 11.0 ms: arithmetic correct.
- System table (CPU, 24 logical processors, two L3 groups, DDR4 3600 x2, slots A2 and B2, 46 SMs, 36 MB L2, 192-bit, driver 610.88, Windows build 26300, HAGS off, Balanced): all match the system and gpu_info lines. HwSchMode 1 means off.

## 2. "What the review changed": does e15a-2 really do it?

- **Warm-up 2 seconds.** Done. Lines 775-778: `while (now_us() - t0 < 2e6) { LaunchKernel(f_read...); StreamSynchronize }`. The run 3 data confirm the card started in P8 at 210 MHz and was at P2, 2805 MHz after the warm-up. OK.
- **"PCIe gen 1" for an idle card.** Not in the new data. Run 3 before_warmup shows P8, 210 MHz, but pcie_gen 4. The "gen 1" detail comes from the old run (the review). NIT: say so, or drop it.
- **Each thread stamps its own start and end.** Done. Lines 480-481 and 489-492. OK. See BUG-2 about skew.
- **Main thread waits on a core not under test instead of spinning.** Partly. Line 499 pins it with `free_lp`. It waits in `join()` while timing (line 488). But (a) it does yield-spin on `ready` while threads start (line 486, before the timed part), and (b) for 12 and 24 threads there is no free core, `free_lp` returns -1, and the main thread is left unpinned. So the 12-thread and 24-thread rows do not get the fix.
- **21 passes, random data.** Done for the buffers (`fill_random`, lines 116 and 1042-1072). 21 passes except one_core (W6).
- **Copies timed two ways.** Done (lines 821-833). NIT: the "wall" time includes two EventRecord calls and the stream sync, so it is not a bare copy-and-wait.
- **Both wait modes, `launch_throughput` renamed.** Done (lines 930-979). The blocking path adds an `EventRecord` call that the spin path does not have, so the blocking-minus-spin gap includes one extra API call. NIT.
- **System line with RAM speed, slots, GPU clocks.** Done. Line 304 and `dram_json`. Fields checked in the data.
- **"The test of RAM shared between the CPU and copies was the review's first missing test."** Partly. Review item M1 was CPU reads, pinned copies AND a GPU kernel running, all at once. The new test has no GPU kernel running. OVERCLAIM: say "the CPU-and-copies part of M1".
- **"The review found no arithmetic errors."** The review says "mostly right". NIT.
- **Not mentioned as fixed, and not fixed:** review NIT-1 (the median of an even number of trials is the upper middle value: `at(0.5)` uses index `(n-1)*0.5+0.5`; for 2000 trials it takes sample 1000, not the average). Difference is tiny. Review MISLEADING-5 (spin vs real engine with busy CPU): the notebook lists it as a next experiment. OK.

## 3. Bugs and misleading parts in e15a-2

**BUG-1. The 24-thread row has a huge start skew that the notebook never mentions.** `start_skew_us` for `all_logical` is 13,280 / 19,050 / 19,597 us (13 to 20 ms). Every other row is under 0.6 ms. One pass takes about 22 ms. So some workers start 13 to 20 ms after the others (about one Windows time slice). The rate is total bytes over (latest end minus earliest start), so this row is not 24 threads reading at the same time. Run 1 and run 2 show minimums of 30.0 and 25.6 GB/s for this row. The notebook's "the second thread of each core adds nothing" rests on this row (46.8, 48.3, 48.6 vs 50.0, 48.5, 50.4). The conclusion is probably right (the memory is the limit), but the row is contaminated and needs a note. Likely cause: no free core for the main thread, so it competes with a spinning worker. I did not prove the cause.

**BUG-2. 12-thread row.** Same issue in smaller form: the main thread is unpinned. Run 2's 12-thread row has min 33.0 and p10 40.2 vs median 48.5. Skew was small (0.5 us), so the damage is probably a worker being preempted during the pass. The medians are fine; the spread is not.

**BUG-3. Copies counted in the contention window include the warm-up pass and the gaps between passes.** `t0` is taken before `ram_row` (line 916), and `ram_row` runs 1 warm-up pass plus 21 timed passes, with thread creation and join between passes. During those gaps the RAM is idle and copies run at full speed. I estimate the window is about 4% longer than the sum of the timed passes (939 copies x 0.77 ms = 0.72 s vs 22 passes x 31.5 ms = 0.69 s). The median per-copy rate is little affected (p90 is 17.0, max 24.9, so the fast copies are the tail). Small, but the notebook calls the 16.5 "copies while the CPU reads" without saying that.

**BUG-4 (small). The copier's pinned source never changes.** Every copy reads the same first 12 MiB of the 256 MiB pinned buffer (`g.pinned`, line 874). The CPU threads stream 1 GiB through the caches in the same time, so I expect the 12 MiB to be evicted from the L3 (two 32 MB groups) between copies, and DMA reads on AMD do not normally allocate in L3. The numbers agree (copies alone 24.5 GB/s, the same as the 26 GB/s link limit). But the probe does not prove it. A cheap fix: rotate the source offset through the whole 256 MiB.

**BUG-5 (small). Copier placement is fine.** Verified from the data: ram_lps = [2,12,4,14,6,16,8,18], copy_lp = 10, main_lp = 20 (from `free_lp`). Copier and main thread are on cores with idle siblings (11 and 21). The copier's spin-wait in `cuStreamSynchronize` runs on its own core, so it does not compete with the RAM threads for CPU. One caveat: CUDA driver threads are not pinned. Not a bug, just not controlled.

**Wall vs GPU timing in pcie_tests.** Correct as coded: the wall clock covers EventRecord, the copy, EventRecord and the sync (lines 820-828). The "GPU" time is e0 to e1. NIT: the 22 us difference includes the two EventRecord calls, so "each small copy-and-wait costs 22 us" is an upper estimate of a bare copy plus sync. For d2h pageable 8 KiB (48 to 55 us wall) the host staging is inside the wall time, as intended.

**Spin vs blocking.** "Spin" is `cuStreamSynchronize` on a context with default flags (auto schedule). The code does not set the spin flag, so "the CPU busy-waits" is the usual behaviour, not a guarantee. NIT.

**SMBIOS parsing.** I checked the offsets against the SMBIOS type 17 layout: size 0x0C, data width 0x0A, locator 0x10, bank 0x11, type 0x12, speed 0x15, configured speed 0x20, extended size 0x1C: all correct. KB/MB size handling is correct. String-table walking is correct for structures with and without strings. No serial or part number is read. Two points:
- NIT: the notebook says the channel guess comes from "the firmware's slot names". The code counts distinct BANK locators ("BANK 1", "BANK 3"), not slots. The guess is fragile: a board that gives every DIMM the same bank string would give 1 channel, and a 4-DIMM board with a different bank string per DIMM would give 4. The notebook is honest that it is a guess; the sentence should name the right field.
- NIT: the `dram_peak_gbs_guess` is 2 x 8 x 3600 / 1000 = 57.6: correct.

**NIT: no "wait" field on the `gpu` rows of pcie_copy.** Harmless.

## 4. Interpretations that go further than the data

**OVERCLAIM-1. "The main finding: CPU reads and copies to the GPU share one RAM budget of about 51 GB/s."**
What the data show: with 8 CPU threads at their ceiling, adding copies cuts CPU reads from 49.3 to 34.4 GB/s (-15) and cuts copies from 24.6 to 16.5 (-8). The sum is 50.5 to 51.4. That is solid and repeated three times.
What it does not show:
- The cause. "Same RAM" may be the DRAM, the memory controller, or the Infinity Fabric link between the I/O die and the CPU or PCIe root. The test cannot tell these apart. The notebook should say "a shared limit somewhere between the two and the DRAM", not "the RAM".
- "About 51 GB/s, the same ceiling as CPU reads alone." The sum (50.5, 51.4, 51.2) is 1 to 5% ABOVE the CPU-alone numbers of the same test (49.3, 48.7, 50.4). Run 2: 51.4 vs 48.7. A 4-thread spread read reached 52.3 in run 3. So 51 is a lower bound for the ceiling, not proof of one number.
- "One byte for one byte." The CPU lost 15.2, 13.9, 15.7 GB/s while the copies moved 16.4, 16.6, 16.5. That is 0.84 to 0.95 CPU bytes lost per copied byte. Close to one, but not equal. Say "about one".
- The test runs with the CPU already at its ceiling. If the CPU is not saturating the memory, copies may be nearly free. The engine's real duty cycle of copies is unknown. Say so.
- The sum adds a median CPU rate to a median copy rate from slightly different windows (BUG-3). It is not one simultaneous total.
- Alternative explanation to mention: simple fair sharing of a saturated memory path between many requesters (8 CPU threads and one DMA stream). The DMA stream loses a third and the CPU loses 30%. This is the same effect, but it means the split depends on how many CPU threads run, which was not varied.
- A source-in-cache explanation is unlikely (BUG-4) but untested.

**OVERCLAIM-2. Hand-off estimate "about 1 to 2.5 ms per token, 10 to 23% of the in-turns time."**
This is derived, not measured. The inputs are 21 layers (from R05/E01, not from E15a), 50 us (two 25 us waits) as the low end and 120 us (the measured spin hand-off) as the high end. Problems:
- "At least 50 us per layer" is not a lower bound. The 25 us wall time includes two EventRecord calls. And a layer needs only ONE wait (GPU to CPU), because the copy back up is queued without waiting. That could make the true cost lower than 50. On the other side:
- All hand-off tests ran with an idle CPU and an idle GPU queue. In the engine all 12 cores are busy, which the notebook itself lists as a future test. The cost could be higher.
- The hand-off was measured in WDDM with HAGS off, with nothing else on the GPU.
- The sentence "almost all of it in the Windows driver, not in moving bytes" is a reasonable reading (6 us of GPU time, 100 to 120 us total) but the probe does not separate driver, WDDM scheduler and wake-up costs. Say "outside the copies themselves".
The notebook does call this a target, which is fair. But the section header "What it means" puts a derived 10 to 23% next to measured numbers. Label it "derived".

**OVERCLAIM-3. "GPU at P2 with full clocks for every GPU test."** SM clock was 2805 MHz against a 3120 MHz maximum (90%). Memory was at 10251 of 10501 MHz (the notebook explains this one). Say "working clocks". Also run 1 and run 2 started with the GPU already at P2 and 29 to 37% GPU use before the warm-up. The notebook's "closed most background apps" does not explain this; it may be the tail of the previous run or the desktop.

**OVERCLAIM-4. "Windows' own search indexer and an update worker were still running."** Not in the data. The probe measured only total busy percent. This comes from the owner or the person who ran it. Say "reported by the person who ran it", or cut it. Also "a quiet PC" in the review section (line 156) contradicts the Conditions section, which says the PC was 6 to 12% busy. The slow LP 0 in e15a-1 is attributed to a busy PC, but e15a-1's main thread was unpinned and spinning, which is another possible cause; the notebook does not claim a cause, only "did not repeat". OK, but "quiet" should go.

**OVERCLAIM-5. "No core is slow."** Per-core medians range from 30.9 to 35.9, a 16% spread. Core 8 (LP 8) was lowest in run 1 (30.9) and core 4 (LP 4) was low in run 1 and run 3 (32.1 and 32.5). Core 2 was highest in runs 1 and 3, lowest-but-two in run 2. The spread is partly run-to-run (e.g. LP 2: 35.4, 32.9, 35.9). "No core is slow" is fair; "all twelve fall between 30.9 and 35.9" is fair. Fine as written.

**OVERCLAIM-6. Medians hide spread.**
- Pinned 8 KiB h2d wall time: 24.3, 45.0, 24.7 us across the three runs. Run 2 was almost double (p90 59 us). The "about 25 us" is the median of three and says nothing about run 2. Same for 64 KiB (25.9, 36.2, 25.7).
- Pageable 12 MiB h2d wall: 1094 / 929 / 915 us (11.5 / 13.5 / 13.8 GB/s). The table shows only the middle value.
- GPU read: median 475.3 equals the maximum (475.6); p10 is 452 to 458 and min 429 to 434. So 475 is the best case, the typical case on a loaded desktop is a few percent lower. The notebook compares 475 to the memory-clock peak without saying that.
Add the ranges or say "median of three, ranges in the raw files".

**OVERCLAIM-7. "Pinned copies run at 26.3 GB/s ... That is normal PCIe overhead."** Probably right, but the probe did not measure the payload size. The review gave a possible cause. It is an explanation, not a measurement.

**Not stated as measured but is derived (list):** the 21-layer count, the 8 KiB = one token's hidden state, 1.5 MiB = one expert, 12 MiB = a layer's 8 experts, the 55 GB/s of R05, the in-turns and side-by-side tok/s, 31.5 GB/s raw link (a formula, not read from the PC), 504 and 492 GB/s peaks (formula from clock and bus width). The notebook labels most of them as ceilings or "on paper". The model-size numbers come from R05, not from this probe; the notebook should say so in the ceiling table.

## 5. Privacy

- The raw files contain: CPU name, Windows build number, GPU name, driver version, board slot names (DIMM_A2, DIMM_B2), bank names, power plan. No user name, host name, serial number, part number, file path or program name. Clean.
- bench/e15a.cpp, kernels.cu, kernels.ptx, kernels_ptx.h, tools and README files: no user names or personal paths. The only path in the program is NVIDIA's standard install folder for nvml.dll.
- The notebook says "the owner" twice (lines 36 and 176). No name. Fine.
- build/ and *.exe are in .gitignore, so the Windows binary (which contains a compiler-library path "/home/runner" and a project URL) is not published. Keep it that way.
- NIT: the board slot names plus exact CPU, GPU and driver build identify the kind of PC, not the person. Acceptable.
- PRIVACY: no findings that need action.

## 6. Other NITs

- The notebook table header row for single-core numbers has an empty-cell layout that renders as a blank line in some viewers (row "1 (each of the 12 cores alone)" has the range in the last column while the three run columns are empty). Consider moving it out of the table.
- Run 3 started with the GPU in P8 and runs 1 and 2 did not. The 2 s warm-up handled it (gpu_read is 475.2 to 475.3 in all three), which is good evidence the fix works.
- The percentile comment at the top of the probe says "nearest-rank"; the code is `index = q*(n-1)+0.5`, which differs from nearest-rank for n=30 (p10 is the 4th smallest, nearest-rank gives the 3rd). Tiny.
