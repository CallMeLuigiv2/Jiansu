# E15d: the hand-off without stream memory operations, side by side, copies beside a kernel

Run 2026-12-12, 00:32 to 01:05, the same boot as E15c-hags (hardware GPU scheduling ON,
`HwSchMode` 2). Probes: `e15c_diag` version 15, `wait_anatomy` version 4, `concur_check` version 5,
`gap_watch` version 1 (new). No model loaded; the status bar was stopped; Task Manager closed.
Commands: `runs.sh`, then `runs-2.sh` (why: below). Tables: `python tools/e15d_tables.py`.

Code checks: a fresh Sonnet review of the whole E15d diff before any run (7 risks, 5 small items,
all fixed), then a second fresh Sonnet check of the fixes (6 fixed, 1 gap: the copy marker's last word
was not cleared between cases, fixed, and `concur_check` ran again in `runs-2.sh`).

## Words

- **kernel mailbox** (km; kg in a CUDA graph): the GPU tells the CPU by a kernel's own write into
  pinned memory, and waits for the CPU inside a kernel that polls pinned memory and then copies the
  CPU's output in. No stream memory operation at all.
- **fused** (fm, fg): the same, but the layer's own work kernel bumps the hidden state, copies it to
  pinned memory and raises the flag (the last block to finish does it).
- **side by side** (suffix s: dss, mgs, kgs, fgs): per layer the GPU reads 16 MiB (attention and
  router), tells the CPU, then reads the other 48 MiB (its own experts) while the CPU works, and waits
  only before the add. **In turns**: the GPU reads all 64 MiB, then the CPU works.
- ds driver sync, mg the stream mailbox in a graph (E15c).
- signal: GPU done to CPU sees it. up: CPU done to GPU sees it. (Clock: a polling kernel, below.)

## 1. The GPU clock steps by 1.024 us

Every raw difference between two GPU stamps is a multiple of 1,024 ns (copy-in: almost all 2,048,
3,072 or 4,096 ns, a few 5,120 and 6,144, nothing that is not a multiple). So `%globaltimer` on this GPU advances in 1.024 us steps, and each GPU
stamp in this project (E15c on) is rounded down by up to 1.024 us. Nothing earlier depended on it
(the effects were tens of us), but sub-microsecond phase numbers below are rounded, not measured.

## 2. Clock line-up: the old method was biased by 8 to 22 us

The polling-kernel calibration (`cal_kernel`, 200 rounds, the best round) has a window bound of
0.85 to 1.25 us in every cell, against 15.7 to 27.0 us for the stream-wait calibration used through
E15c-hags. Its offset differs from the stream one by +8.5 to +22.5 us (poll minus stream) in 115 of
the 116 cells; the one exception, -7.25 (kg beside 4-read frames), is inside that cell's stream bound
of 17.2 us. With the 1.024 us clock step on both stamps, a phase can still be off by up to about 2 us.
That bias accounts for E15c-hags's negative driver_sync splits: driver sync's signal phase reads
1.3 to 2.4 us with the poll line-up, and the stream line-up's offset is 10 to 18 us off (median 13)
in the driver sync cells, in the direction that makes it negative (inferred from these cells;
E15c-hags itself was not re-timed).

## 3. Tokens: the kernel hand-off beats driver sync; side by side saves about 2,300 us

Median us per token, quiet PC, base workers (two runs; `b-quiet`, `b-quiet-rep2`):

| hand-off | in turns | side by side |
|---|---|---|
| driver sync (ds) | 8,850 / 8,986 | 6,524 / 6,520 |
| stream mailbox, graph (mg) | 9,756 / 9,840 | 7,499 / 7,172 |
| kernel mailbox (km, no graph) | 9,009 / - | - |
| kernel mailbox, graph (kg) | 8,589 / 8,471 | 6,412 / 6,217 |
| fused (fm, no graph) | 8,715 / - | - |
| fused, graph (fg) | 8,460 / 8,437 | 6,388 / 6,398 |

- signal + up per layer: kernel mailbox and fused 2.7 to 3.1 us; driver sync 11.4 to 13.4; stream
  mailbox 34.8 to 48.7.
- In every run under the same conditions (quiet, background load, both worker variants): kg and fg
  beat ds in all 14 in-turns pairings (by 157 to 721 us, median 411 and 495) and kgs and fgs beat dss
  in all 13 side-by-side pairings (by 112 to 516 us, median 320 and 384). The same cell moved up to
  327 us between the two quiet runs, so the side-by-side margin is real but not much bigger.
- Side by side saved 2,150 to 2,525 us per token for driver sync in all 13 pairings (24 to 27 %), and
  about the same for every hand-off (kg and fg 2,039 to 2,460, mg 2,256 to 2,667). That is the GPU work it hides: the gpu phase falls from 144 to
  152 us per layer to 38 to 43 (quiet runs), about 107 us times 21 layers.
- dss pays its event record, 48 MiB launch and flush before it waits: 4.8 to 6.9 us median per layer
  (p99 9.0 to 14.5), inside its signal phase.

## 4. Copies run beside a kernel

`concur_check` (second pass): a copy in stream 2 beside stream 1's 50 ms one-block kernel ran at once
in all 18 cases (3 cases x 2 priorities x 3 reps). 8 KiB to the host showed 9 to 19 us after its first
enqueue call (8 KiB there and back: 14 to 22 us); a 64 MiB copy to the GPU then 8 KiB back, 2.559 to 2.564 ms (26 GB/s). Stream 1's kernel
still took 50.01 ms. The tiny-work verdicts were as in E15c-hags.

## 5. wait_anatomy: what follows a wait

- A blocked wait answered by a tiny kernel: 3.6 to 4.7 us after the CPU's write (D = 30 and 100 us;
  one reading 9.2), against 26 to 42 us for a write. At D = 0 (the GPU had not reached the wait yet):
  24.7 to 29.1 us against 48.9 to 59.9.
- Trains: stream writes 23.9 to 28.2 us apart from the third on, also inside a graph (23.8 to 24.2).
  Kernels 3.8 to 4.5 us apart on a stream, 1.1 us apart inside a graph (the GPU's own pace). The 4 us
  on a stream is consistent with the CPU's enqueue pace (4.2 us per launch call for 8 kernels), though
  64 kernels in a row cost 6.4 to 6.7 us per call and ran 3.0 to 4.4 us apart. Event records bring no
  extra interrupts (0.33 to 0.35 LP 0 interrupts per kernel either way); with them each enqueue call
  costs a few us more (8 kernels and 8 records: 36.0 to 40.3 us, against 33.7 to 34.0) and the
  kernels ran 4.1 to 4.5 us apart (against 3.8 to 4.2).
- A graph launch call: 4.0 to 4.2 us for 8 kernels, 13.9 to 14.0 for 64; 31.2 to 31.3 for 8 writes,
  29.0 to 29.2 for 4 kernels and 4 writes, 61.1 to 63.4 for 8 waits and 8 writes. Memory operations in
  a graph make its launch call 7 to 16 times as slow, but not by a fixed amount per node (4 writes
  after kernels cost about as much as 8 writes in a row). On a stream: 4.2 us per kernel launch call
  (8 kernels: 33.7 to 34.0 us), 6.4 to 6.7 for 64 in a row.
- REF: a polling kernel round trip, 2.0 us in all three runs.

## 6. Other programs' frames: a polling kernel holds the GPU, and the GPU switches every 1.2 ms

G: a second context (standing in for another program) draws a frame every 16.7 ms, each frame 1 or 8
reads of 64 MiB (about 146 us each alone). Its frame time, mean us:

| our side | 1 read | 8 reads |
|---|---|---|
| nothing (idle) | 164 | 1,171 |
| driver sync (ds) | 350 | 1,746 |
| stream mailbox (mg) | 372 | 1,602 |
| kernel mailbox (kg) | 754 | 2,871 |
| fused (fg) | 782 | 2,892 |
| kernel mailbox, side by side (kgs) | 838 | 2,845 |

So beside the kernel hand-offs (in turns or side by side), other programs' frames take 1.6 to 2.4
times as long as beside driver sync in turns, which itself slows them (350 against 164 us idle; 1,746
against 1,171). Our own tokens: kg and ds level with 1-read frames (kg 9,133 us, ds 9,043), kg ahead
with 8 (9,598 against 9,732); fg 8,712 and 9,721; kgs 6,267 and 6,548.

Why. The 8 KiB copy-in after a kernel wait takes 2 to 4 us, but a few of them took far longer, and
the length of those pauses depends on the other program's frame. Cells: the first pass's G cells
(1 and 8 reads: kg, fg, kgs) and `g-slice` (kg beside frames of 2, 4, 16 and 32 reads, 1,000 tokens
each). The first pass printed only the six most common copy-in values, so it may hide pauses.

| other program's frame | its work alone (about) | pauses near its work, us | pauses near 1.2 ms, us | its frame beside kg, us |
|---|---|---|---|---|
| 1 read | 0.15 ms | 286 (kg), 284 (kgs) | none | 754 |
| 2 reads | 0.3 ms | 427 | none | 954 |
| 4 reads | 0.6 ms | 713 to 718 (four) | none | 1,245 |
| 8 reads | 1.2 ms | none | 1,199 to 1,201 (two in fg, three in kgs; none seen in kg) | 2,871 |
| 16 reads | 2.3 ms | none | 1,198 to 1,201 (five) | 5,243 |
| 32 reads | 4.7 ms | none | 1,200 (one) | 9,760 |

The same cells also had smaller pauses of 160 to 265 us (262 with 2 reads, 160 to 265 with 4, 265
with 32), the size of the quiet-PC pauses below. Reading: when the other program's frame is short, our
kernel pauses for about its work plus 120 to 140 us; when the frame is longer than about 1.1 ms, the
pause is 1.198 to 1.201 ms (at least 11 times, in 4 cells, never longer among the values printed). That is consistent with
hardware GPU scheduling running one context at a time and switching after a time slice of about
1.2 ms when both have work (inferred from these pause sizes; no setting or priority was varied). A
polling kernel always has work, so another program then gets every other slice: 32 reads took 9.8 ms
beside kg instead of about 4.7 alone. Driver sync and the stream mailbox leave the GPU idle while the
CPU works, and other programs use those gaps.

The quiet runs had pauses of 163 to 265 us too (at least six in the 16 quiet cells with a kernel
wait, about 10,500 copy-ins each; those runs printed only the six most common values, so there may
be more), the size of a small frame: most likely the desktop compositor drawing (not tested).

## 7. One 300 ms stall, and whole-machine freezes from the firmware TPM

The first noise run (`b-noise`) stopped in its 54th of 56 cells (high-priority workers, 12 heavy
noise threads, dss): "worker threads did not finish in 300 ms". In every other token of that run the
longest was 42 ms, and with high-priority workers at most 23 ms (16 ms in the three runs after). The same variant and load ran three
more times without it (`runs-2.sh`); the three cells that never ran are in those. No Windows log has
an error, a driver reset or a thermal event at that time. The probe's error now names the
dispatcher's largest gap and each worker's state, so the next one will say which thread stopped.

To find what stops a pinned, high-priority thread, `gap_watch` (new) spins one on each of the
probe's LPs (2, 4 to 22) and records every gap over 0.2 ms with the clock time (180 s with the noise
load, then 600 s without):

- 112 gaps over 1 ms. 55 of them are the five all-LP freezes below (11 LPs each); the other 57 fall
  in 47 moments, 38 of them on one LP and the rest on two or three, mostly 1 to 5 ms; three of 6.4 to
  7.4 ms; one of 15 ms and one of 25 ms, both on LP 8 alone.
- 32 of those 47 moments start inside the 5 s windows in which the motherboard vendor's utility runs
  its PowerShell WMI query (every 30 s, from about :21.6 and :51.6). Those windows cover a sixth of
  the time, so chance would give about 8: the utility's polling very likely causes most of these
  single-LP stops.
- Five times all 11 watched LPs stopped at the same moment for 1.6 to 1.8 ms (about once every 2.6
  minutes, with no TPM requests of ours). Four of the five were followed 0.33
  to 0.41 s later by a pair of events from Windows' account sign-in service (AAD), which uses the
  TPM for its device key; every such pair in those windows followed one.
- The TPM here is AMD's firmware TPM. `tpm_poke` (new) asked it for 8 random bytes 40 times, 3 s
  apart, while `gap_watch` ran: 29 requests took 21 to 23 ms, and every one of the 29 came with all
  11 watched LPs stopped for 1.5 to 1.9 ms, starting 0 to 9 ms into the request. The other 11 took 1.75 to 1.78 ms
  and stopped nothing. In 135 s there was one freeze with no request near it.

So a TPM random-bytes request that takes about 21 ms comes with a stop of every watched core of
about 1.7 ms (29 of 29); the fast ones, probably answered without the firmware, stop nothing. One
command, one boot: whether every slow firmware-TPM command does the same is inferred, not tested.
AMD documented longer pauses of this kind, fTPM memory transactions in the board's SPI flash, and
shipped a fix in AGESA 1.2.0.7 in 2022 (AMD support article PA-410,
https://www.amd.com/en/resources/support-articles/faqs/PA-410.html); this BIOS is from February 2023. Whether the 300 ms stall was a long firmware
operation is not proven: it was one event, with no sign-in event near it, and testing it would mean
writing to the TPM (not done).

Other things on the PC, from the event logs: the motherboard vendor's utility (above) queries its own
processes through PowerShell and WMI every 30 s, about 5 s each time. The freeze at 00:53:25.073 also
falls in one of its windows; the other four do not. A Hyper-V network-switch statistics event comes
every 1 to 6 minutes; it is not tied to the freezes (three came with none).

## What it means

All of this is with HAGS on, for a simulated token, with the probe's own second context standing in
for another program.

1. **Hand-off: the kernel mailbox or the fused write, in a graph, is fastest for us** (signal + up
   2.7 to 3.1 us per layer; 112 to 721 us per token faster than driver sync in all 27 conditions).
   **But it takes the GPU from other programs**: their frames took 1.6 to 2.4 times as long as beside
   driver sync, and work longer than about 1.2 ms appears to get every other slice. If the PC is used
   for other GPU work while the model runs, driver sync is the polite choice (median 411 to 495 us
   per token slower in turns, 320 to 384 side by side). C1 should offer both.
2. **Side by side (C2) saves about 2,300 us per token** (about 23 to 28 % across the hand-offs): do it.
3. **A prefetch on a side stream (C3) runs beside a kernel**: 64 MiB at 26 GB/s beside a one-block
   kernel (a full-GPU kernel beside it is not tested).
4. **A GPU-side wait needs a way back.** Every core stopped for about 1.7 ms about once every few
   minutes (likely slow firmware-TPM requests: 4 of the 5 came just before sign-in events, and every
   slow request of ours did it), single threads for 1 to 5 ms more often, and once a thread made no
   progress for 300 ms or more. A GPU wait that gives up must be relaunched, not end
   the program; its limit must stay under the 2 s GPU timeout.
5. Line the clocks up with a polling kernel; the GPU clock steps by 1.024 us.
6. Graph launches cost 4 us for 8 kernels, 29 to 63 us once memory operations are in the graph.

## Still open

| question | way to test |
|---|---|
| What stopped the probe for 300 ms | not seen again in a five-hour loop of the same setting (607 passes); the loop found the same kind of stop at 13 to 65 ms, mostly a worker on LP 8 kept off the CPU, and two driver waits of about a second: `results/E15d-stall/NOTES.md` |
| Why a stream write costs about 25 us with HAGS on | HAGS-on admin trace, part A (`tools/admin_trace_hags.ps1`; owner's call) |
| The kernel mailbox with HAGS off | the same cells after a restart with HAGS off (owner's call) |
| Is the 1.2 ms cap a time slice, can it be changed, and does priority change it | look for a documented setting; a run with a high-priority stream for the polling kernel; frames of 5 to 7 reads (work near 1.2 ms) |
| The 160 to 265 us pauses on a quiet PC | count them against what the screen draws |
| Single-LP gaps of 15 and 25 ms on LP 8 | the same admin trace |
| Does a copy slow a full-GPU kernel (or the reverse) | concur_check with a full-GPU kernel in stream 1 |

## Limits

- One boot, one night, a simulated token (no model), HAGS on only. The "other program" in G is the
  probe's own second context. The TPM test used one read-only command, 40 times.
- Run-to-run spread of a cell's median: up to 327 us between the two quiet runs.
- The phase numbers carry the GPU clock's 1.024 us step and the calibration's 1 us bound.
