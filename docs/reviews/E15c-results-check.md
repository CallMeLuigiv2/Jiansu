# E15c results check

Checked: the E15c section of docs/LAB-NOTEBOOK.md and the two "Corrected by" notes, against results/E15c/run-1..3.jsonl (recomputed with my own Python), summary.md (regenerated with tools/e15c_summary.py: identical to the file) and bench/e15c.cpp (where a claim depends on it).

## Summary

1. Almost every number in the tables matches the raw data (104 clean cells, 277,200 hops, all Result 1 ranges, all Result 3 rows, the per-token estimates).
2. No number in a table is wrong. The problems are in the sentences around them.
3. Biggest problems: "22% less" compares different sets of cells (matched cells give 16 to 21%), Result 4's "only ... 0 of 15" rests on p90 alone (copy-engine cells also had worst tokens of 37 to 87 ms), and "not the waiting" is too strong (about 28 us of the 100 to 120 us is still waiting and signalling).
4. Several causes are stated or implied without a test (LP 0 for the unpinned slow run, the kernel-to-copy switch, host_func driver-thread movement, "graphs pay off").
5. The script computes what the entry says (clean rule, median of cell medians, min to max ranges).

## WRONG

None found in the tables. One sentence is close; see O-4 (worst tokens "only" in 6 cells), which I rate OVERCLAIM, not WRONG, because the numbers it quotes are right.

## OVERCLAIM

**O-1. "In `layer_like`, 11.4 ms becomes 8.9 ms per simulated token (22% less)."**
- 11,388 us is the median of 5 clean cells of copy-engine `driver_sync` (runs 1, 2, 3). 8,931 us is the median of 4 clean cells of zero-copy `mailbox_graph`. Those 4 cells are runs 1 and 3 only. Run 2 has no clean `mailbox_graph` cell, but run 2's copy-engine `driver_sync` cells are the slowest (11,726 and 12,293). So the 22% is helped by which cells survived.
- Same run and placement, both clean: run 1 all_cores 11,388 to 8,999 (21.0%); run 1 no_core0 10,647 to 8,910 (16.3%); run 3 no_core0 10,874 to 8,880 (18.3%). Run 3 all_cores is not clean. Median of the three is 18%, range 16 to 21%.
- Right wording: "about 16 to 21% less, in matched cells (11.4 to 8.9 ms is the headline of unmatched medians)."
- The same applies to item 1 of "What it means": "1.2 to 2.4 ms" is correct for clean matched pairs (1,207 to 2,380 us). It is fine.

**O-2. Result 2 title and "So most of E15a's 100 to 120 us was this, not the CPU's wait."**
- Supported: signal_only `driver_sync` copy engine is 122 us per layer above the work (107 to 145), which matches E15a. Zero-copy `driver_sync` is 35 us (31 to 43). The difference, about 87 us, is transport. So most (about 70%) is the copy engines.
- Not supported: "not the waiting". With zero copy the driver wait still leaves about 28 us per layer above the chain (24.6 to 35.5), against 3.4 for the mailbox graph. About a quarter of E15a's number is wait and signalling.
- Right wording: "about 85 of the 120 us was the copy engines; about 30 us was the wait and signalling."

**O-3. "the cost is in going between kernels and copies in one stream, not in the bytes."**
- The data show chain minus work is 115 to 185 us for copies and 6 to 8 us for the kernel transport, and E15a copies alone are 3.3 us. The probe has no test of copies back to back without kernels, or of kernels alone with the same stream waits. So "the cost is in going between kernels and copies" is a guess. The next sentence ("Why ... is not known") is honest, but this one is stated as fact.
- Also, "6 to 8 us by kernel" holds for signal_only (6.4 to 8.1). For layer_like the clean zero-copy range is 5.8 to 26.7 us (median 6.3). The Result 2 table row (152.0 to 172.6) shows this; the bullet text does not.

**O-4. Result 4: "appeared only in zero-copy `layer_like` cells that queue the whole token at once: 6 of 12 ... none ... in any copy-engine cell (0 of 15)."**
- Counts check out if "slow" means p90 at least 1.37 times the median: host_func run 1 all_cores 1.69; host_func_graph run 1 all_cores 1.37; host_func_graph run 3 no_core0 1.55; mailbox run 1 all_cores 2.03; mailbox_graph run 1 all_cores 2.08; mailbox_graph run 3 no_core0 1.90. That is 6 of 12. The 12 is right (4 mechanisms x 3 placements-runs). zero-copy `driver_sync` 0 of 3 (p90 ratio 1.03 to 1.04). Copy engine 0 of 15 (max p90 ratio 1.12).
- But the entry then uses worst tokens (30 to 44 ms) as the evidence of slow tokens, and by that measure the "only" fails in the same quietest cells:
  - copy-engine host_func, run 1 all_cores: worst token 86.8 ms (7.3x the median), p90 1.04.
  - copy-engine driver_sync, run 3 no_core0: 37.8 ms (3.5x).
  - copy-engine host_func_graph, run 1 all_cores: 33.7 ms; run 3 no_core0: 24.8 ms.
  - zero-copy mailbox, run 1 no_core0: 49.4 ms; run 3 no_core0: 62.8 ms (7.1x). These two are outside the "6" because their p90 is normal.
  - zero-copy driver_sync, run 3 no_core0: 12.9 ms (1.4x). This is the only quiet-set cell family with no big outlier.
- So the p90 test finds cells with many slow tokens (10 or more of 100). Rare single slow tokens occur in copy-engine cells too. The sentence should say "frequent slow tokens (p90 above 1.4 times the median)", and the Limits line "Nothing here supports a claim about rare slow tokens" should be echoed in Result 4.
- "against a 9 ms median": the 6 cells' medians are 8.9 to 10.2 ms (host_func cells about 10). Minor.
- The 6 are not spread evenly: all 4 non-driver_sync zero-copy cells of run 1 all_cores are slow; only 2 of 8 in the no_core0 cells (both run 3). This looks like a placement or time effect, which contradicts "all_cores against no_core0: no clear difference" in Result 3 (that statement is about medians; the tails do differ). One more reason not to rank the mailbox on this.
- Selection "quietest cells (run 1, and run 3's no_core0 half)": picked because the clock stayed high, which is sensible, but run 3 started at 16.4% background CPU. It is a rule fixed after the data, like the clean rule. State that.

**O-5. "Queuing a whole token costs the CPU 155 to 265 us (zero-copy mailbox) and 78 to 113 us when a graph is replayed (`enqueue`). Graphs pay off."**
- 155 and 265 are the medians of two settings (signal_only 154.8, layer_like 263.9); 78 and 113 likewise (77.7, 113.4). The real clean ranges are 118 to 287 us and 47 to 118 us. Say "medians".
- "Graphs pay off" is true for the CPU's queuing time. For token time it is true in signal_only zero-copy (436 to 265 us) but not in layer_like (8,913 mailbox vs 8,931 mailbox_graph), and for host_func the entry's own Limits say a few-us difference is not supported. Say "graphs cut the queuing time; the token time gain shows only when the GPU work is tiny."

**O-6. "Its CPU function ran on a driver thread that moved over 7 to 15 logical processors within one cell ..."**
- The numbers are right (zero-copy cells: 7 to 15 LPs). In the paragraph it reads as the reason `host_func` is slower. No test links the two (no control that pins the callback thread). Say "not known whether this is the reason".
- "slower than `driver_sync` in every clean zero-copy comparison ... by 0.35 to 1.2 ms": checked. 11 matched clean pairs (6 signal_only, 5 layer_like), differences 337 to 1,188 us. Rounding: 0.34, not 0.35 (run 2 all_cores layer_like, 337 us). The claim holds. The same table cell (run 2 all_cores `driver_sync`) has p90 3.9x, so that difference is partly the baseline's own slow tokens.

**O-7. "Cause unknown. A guess, not tested: Windows handles the GPU's interrupts on LP 0, and each GPU write to host memory raises one."**
- Labelled as a guess, so acceptable. The second half ("each GPU write ... raises one") is a stronger mechanism than the first and has no support. Drop it or soften it.

**O-8. Result 1: "an unpinned thread sometimes starts on LP 0 (run 1 did, from idle: 17.9 us)."**
- The data have the unpinned from_idle medians 17.9 (run 1), 5.8 (run 2), 5.9 (run 3), but the probe does not record which LP the unpinned thread ran on. The explanation fits (17.9 equals the LP 0 from-idle value), but it is an inference. Say "probably".
- Related: LP 0 is slower warm (22.6 to 23.4 us) than from idle (17.9 to 18.3 us), the opposite direction from every other LP (5.9 down to 4.0). The table shows it, the text does not mention it. A reader will wonder.

**O-9. "So LP 0 is not slow in general; only the GPU path is."**
- The CPU-only control checks one thing: a spin ping-pong between two threads (LP 0 and partner LP 4; 0.09 to 0.10 us, against 0.065 to 0.095 for LPs 1 to 11 and 0.28 to 0.305 for LPs 12 to 23). It rules out a slow cache line hand-off. It does not rule out other CPU slowness on LP 0 (for example, interrupts landing there only while the GPU is busy). Say "LP 0 is normal at CPU-to-CPU signalling".

## MINOR

- "0.7 to 1.4 ms" for copy-engine mailbox enqueue: clean cells 0.70 to 1.33 ms, all cells 0.70 to 1.43. Fine. "mostly because" holds for mailbox (token +1,078 us in signal_only vs enqueue 984; +984 vs 910 in layer_like) but not for layer_like mailbox_graph (token +548 us vs enqueue 793 us).
- "The mailbox saves a further 0.05 to 0.55 ms (same run and placement)": quiet cells give 0.05 to 0.53 ms (mailbox_graph 48, 530, 192 us; mailbox 157, 527, 179 us). All clean matched cells give up to 0.78 ms (run 3 all_cores). 0.05 ms is 2 us per layer, below what the Limits say the data support. Result 4 later says "0.1 to 0.5 ms"; make the two agree.
- "In some of their `layer_like` cells the GPU clock fell (to 555 to 1,890 MHz) and the GPU baseline doubled": range is right. Baseline doubled in 8 of the 11 clock-fall cells; in the other three the clock fell to 1,470 to 1,590 MHz with the baseline within 2%. Also 4 of the 16 excluded cells are `signal_only` cells whose 2 us baseline moved 12 to 25% at normal clock, including one in the quiet run 1 (baseline 1.9 to 2.4 us). The entry says the rule was about clock drops.
- Conditions: "the order of the tests rotated ... placements swapped": placements swapped only in run 2 (runs 1 and 3 both start with all_cores). Mechanism order and LP order did rotate.
- Result 1 cpu_pingpong ranges: LPs 1 to 11 is 0.065 to 0.095 ("0.07 to 0.10" in the entry); LPs 12 to 23 is 0.28 to 0.305 ("0.28 to 0.30"). Rounding only.
- "LP 1 (the other half of core 0)" is a topology assumption not recorded in the data.
- "about a minute per run", "overlapped with use of the PC": not in the files.
- Result 3 intro says "median of the cells' medians", and the script does that. Row counts differ (4 to 6 clean cells per row, listed in summary.md but not in the entry). Add the count column or a note.
- "Hand-off estimate per token": 2.3 to 3.6 ms is 108.4 to 173.5 us x 21 = 2.28 to 3.64 ms. Correct. 0.45 to 0.65 ms is 21.3 to 31.5 us x 21 = 0.45 to 0.66 ms. Correct. Both use the "above work" column that the Limits say also absorbs clock changes.

## Checked and correct

- 120 cells, all data checks passed, 277,200 hops (120 x 110 tokens x 21 layers; every cell has hops_checked 2,310).
- 104 clean cells; rule in script equals rule in entry (baseline_stable = after/before ratio between 0.9 and 1.1, and clock at least 2,700 MHz after).
- Background CPU: run 1 3.7% and 2.2%; run 2 4.2% and 8.8%; run 3 16.4% and 4.6%.
- Result 1 table (LP 0 from idle 17.9 to 18.3, warm 22.6 to 23.4; LP 1 5.9 and 4.0 to 4.1; LPs 2 to 23 5.8 to 6.0 and 4.0 to 4.1; unpinned 5.8 to 18.0 and 4.0; core 0 taken, 4.0), same in all three runs and every repeat.
- Result 2 table: all six ranges match clean cells (GPU work 1.9 to 2.2 and 145.8 to 158.8; chains 116.6 to 187.9, 267.9 to 327.1, 8.4 to 10.1, 152.0 to 172.6); "115 to 185" is chain minus work for signal_only (114.6 to 185.9); "-42 to +33" matches.
- Result 3 table: all 16 rows equal summary.md and my recomputation.
- E15a cross references: 3.3 us per 8 KiB copy, 100 to 120 us hand-off, 1 to 2.5 ms per token estimate, all in the notebook.
- Both "Corrected by" notes agree with the section (115 to 185 us; 6 to 8 us; slow mode is LP 0). The first note's "the CPU's wait" has the same O-2 caveat.
