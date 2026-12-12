# E15c-diag results check 2 (notebook entry and Alexandria text)

Checker: Claude Sonnet, fresh; did not write the text or the code; read the result files

Read: the E15c-diag section of docs/LAB-NOTEBOOK.md and its forward pointers, results/E15c-diag/NOTES.md, the final-b high-priority and callback-ideal files, final-e, final-h-idle, the table script output, and `git diff` of Alexandria. I ran no probe and nothing on the GPU. I ran only read-only Python on the result files.

Count: WRONG 0, MISLEADING 2, MINOR 5, CONFIRMED 14.

## WRONG

None. Both WRONG items of the first check (ideal-LP-3 row; the program named in NOTES.md line 3) are fixed. No privacy leak found.

## MISLEADING

M1. Alexandria P01, C1: "Slow tokens, settled by E15c-diag ... one of the engine's pinned threads was off the CPU when it should have run." The notebook is more careful. It says 276 of 1,877 slow tokens (15%) name no thread, and that the detector measures time off the CPU, not who took the LP. Also, E15c's frequent slow tokens in quiet mailbox cells (more than 10%) did not come back in E15c-diag's quiet run: `final-b-quiet` has 0 slow of 500 for both mailbox cells. The cause was found under load and for `host_func`, then applied to the old quiet cells by analogy. Neither the notebook pointer (line 481) nor Alexandria says so. Fix: "mostly explained", and one sentence: "E15c's quiet mailbox slow tokens did not recur in the quiet rerun."

M2. Same Alexandria bullet and "Three more" bullet: "removed nearly all slow tokens", "kept the driver's callback thread off the workers' processors" and "it stayed at 10.3 to 10.5 ms" have no "one run per cell". The notebook says each cell ran once (the callback test has two ideal LPs, one run each). Fix: add "(one run per cell)" in Alexandria.

## MINOR

m1. Notebook heading "High priority protects against the driver's thread too" is firmer than one run per cell. The text under it says "Each cell ran once", so the data are stated. Soften the heading to "In one run per cell, high priority also kept the driver's thread off the workers' LP". Also the 12-heavy cells still had 7 and 4 slow tokens; their cause is not given.

m2. Power-state note: "Halving the memory clock at gen 4 (P3) changes nothing". The data are 4.1 us against 4.0 to 4.1 us. "Changes almost nothing (4.1 against 4.0)" is exact.

m3. "Still open" power-state row and the note: in final-h-idle, LP 0 from idle sat in P2 (SM about 2,400 MHz) for 8 slices, while LP 2 from idle sat in P5 from the first slice. So "from idle" differs inside one probe too, not only between probes. The LP 0 fact is in Result 2, but the P8/P5 open question does not mention it. Add it to that row.

m4. Alexandria C9 says a second stream "never ran beside the first". The notebook says: observed, 36 of 36, tiny work only, copies untested. Use "did not, in 36 of 36 cases, with tiny work".

m5. Alexandria says stream 1 "ran one small kernel". It was a 50 ms one-block kernel, or a 100 ms held wait. Say "one-block kernel of 50 ms". The C3 text "waited the whole 50 ms ... in 36 of 36 cases" mixes in the 100 ms wait cases.

## CONFIRMED

- High-priority table, every number. Ideal 14: normal priority slow 7 / 77 / 155 and median 26.3 ms at 24 light; highest 0 / 0 / 7 and 10.5 ms (10,520 us). Ideal 15: 6 / 82 / 114 and 28.0 ms; highest 0 / 0 / 4 and 10.3 ms (10,323 us). Each cell has 8,400 layers (sum of the LP counts), and LP 14 does not appear in any of the six high-priority cells.
- "With our workers above it, Windows ran the callback thread somewhere else." Matches: 0 of 8,400 on LP 14 in all six cells, against 1,112 / 1,346 on LP 14 at normal priority under 24 light. "Each cell ran once" is stated. The claim is about this PC, this run, and the sentence itself is no stronger than the data. Only the heading (m1) is firm.
- Callback-ideal table, all 18 cells, including the fixed ideal-LP-3 row: late starts on LP 14 are 2 (24 light) and 3 (12 heavy), slow 3 and 32, medians 10.2 and 10.1 ms, quiet 0 / 9.9 ms. The 972 of 976, 13 of 8,400, and "no late start on the callback's own LP" for ideal 3 are right.
- Power-state table: P2 4.0 to 4.1 us (37 slices); P3 4.1 us, 5,001 MHz, gen 4, from 3,811 ms ("3.8 s"); P5 5.6 to 5.9 us, 810 MHz, gen 2, in final-h-idle LP 2, P5 at the first slice (201 ms); P8 8.7 to 8.8 us, 405 MHz, gen 1, 50 slices to 5,020 ms. The source column is right for each row. The P5 and P8 numbers are no longer mixed up.
- "E15c's 4.0 warm, 5.8 from idle matches P2 and P5": right.
- Changed headings of Results 1 to 4: each now says what is shown. Result 3 and 4 body text carries the "not shown" and "does not separate" limits.
- Advice 2 and 5 match the data and the hedges (copies in a second stream untested). The new "Still open" row (cost to other programs of high-priority workers on a full PC) matches the Limits text.
- Fixes of the first check's MISLEADING items are in the text: "first batch" row note, memory clock, 277 to 1,555, 63.7 to 64.5, 30 to 5,589, background CPU 0.85 to 8.75%.
- Alexandria L7: "5 s ... kept it in P8 (8.7 us against 4.0)" and "another probe: P5 within 200 ms" match final-e and final-h-idle.
- Alexandria L2, C1 engine-change text, C9 and "Order" row: no claim stronger than the notebook (hedges "fits ... not shown directly" kept), except m4, m5.
- KTransformers bullet: "15 slow tokens of 500 ... landed next to a worker" (final-b-quiet host_func, ideal 22, 19 late starts on LP 20); 59.5 against 37.7 us; "10 to 26 to 28 ms"; "10.3 to 10.5 ms" at 24 light with high priority. All match.
- Slow-token figures quoted in Alexandria (19 / 24 / 21 / 20 against 0 / 0 / 2 / 0; 4.3 and 9.3 ms against 0.38 and 0.54 ms) match the notebook tables.
- Privacy, jiansu (all changed and untracked files, including results/E15c-diag): no person names, no e-mail, no user folders, no names of non-Windows programs. Process and module names in result files are only probe, System, other, dwm, lsass, ntdll.dll, nvcuda64.dll, who_wakes.exe (plus the probe's own e15c_diag2.exe in a note). "Owner" appears only as a role. NOTES.md line 3 now says "background programs closed". The reviews name only "Claude".
- Privacy, Alexandria diff: none found.
- NOTES.md last two sections agree with the notebook and the files (ideal 14/15 numbers, 10.2/10.5/10.2 against 10.2/26.3/18.0).
