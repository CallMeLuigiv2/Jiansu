Review of E15a (bench/e15a.cpp at 2026-12-11) by a second model (Sonnet), which did not write the code.

I read the code, the kernels, the build scripts and both outputs. I did not build or run anything. Line numbers are for bench/e15a.cpp unless stated.

Names for the outputs: "run 1 (busy PC, old warm-up)" and "run 2 (GPU only, current code)".

## Short verdict

The arithmetic is mostly right. Bytes, GB (1e9) and the time-to-rate inversion all check out. The weak spots are in what is measured, not in the sums:

- The pageable copy timings and the small-copy timings are GPU-timeline slices, not what a CPU thread waits.
- The 1-thread RAM number lands on the busiest core.
- All RAM numbers come from run 1, which is old code on a busy PC.
- The paper peaks (57.6 GB/s RAM, 504 GB/s VRAM) are assumed, never read from the machine.

## 1. Bugs and misleading names

**BUG-1. The 1-thread RAM numbers are measured on logical processor 0.** Lines 184-190 and 213-215.
- `spread` starts with the first core of L3 group 0, which is LP 0. LP 0 is the usual home of interrupts, DPCs and background work, and its SMT sibling is LP 1.
- Run 1: 1 thread on LP 0 gave 20.1 GB/s. 1 thread on LP 12 (L3 group 1, `one_l3_group_1`) gave 28.6 GB/s. That is 42% higher on the same kind of core.
- The same thing probably distorts the n=2 and n=3 spread rows, because LP 0 is in every spread set.
- My explanation: LP 0 is busy with system work, or its sibling LP 1 is busy and shares its load buffers. Confidence: medium-low. A different CCD silicon or boost behaviour is possible but less likely for a memory-bound loop.
- To settle it: run 1 thread on each of the 12 cores in turn, with the main thread parked on a core that is not under test, on a quiet PC. Log the busy % of the sibling LP.

**BUG-2. The main thread spins and is not pinned.** Lines 154-159.
- It busy-waits on `ready` and `done`. With 24 workers (`all_logical`) every logical processor is taken, so the main thread steals time from one worker. With 12 workers it lands on an SMT sibling of a worker.
- Result: the 12-thread and 24-thread rows are biased a little low. In run 1, 12 threads (42.6) is below 10 threads (43.6), and 6 threads (37.5) is below 4 threads (39.4). Noise from the busy PC also contributes.
- Fix: block with a condition variable or an event, or pin the main thread to an LP that is not in the set. Better: each worker takes its own QPC start/end stamp, and the rate is total bytes / (latest end - earliest start). This also shows thread skew directly.

**BUG-3. Every RAM number comes from run 1, which is old code on a busy PC.** There is no `background_cpu` line in run 1, so the load is unknown. Run 2 was GPU-only. The RAM section has not been run with the current code on a quiet PC. Treat all `ram_read` rows as provisional. Run 2 shows 7.7% background CPU even with fewer apps, which is about 1.9 logical processors of other work.

**BUG-4 (small). Passes are short and only 9 per row.** One pass moves 1 GiB, which takes about 25 ms at 43 GB/s. One 15 ms preemption cuts that pass in half (run 1 12-thread min 21.99). With 9 trials, `p10` is the 2nd smallest and `p90` the 8th (index math at lines 56-58), so they are not real percentiles. The median is fine. Longer passes or more of them would help. Sustained behaviour over minutes is not measured at all (see M7).

**MISLEADING-1. `pcie_time` / `pcie_rate` for pageable memory.** Lines 534-559.
- The time is the gap between two GPU events. For pageable copies the driver first copies into its own pinned staging buffer on the CPU. Part or all of that CPU time can fall before event e0 is executed or after the DMA, so it is not in the window. Evidence: pageable H2D at 8 KiB (2.98 us median, p10 2.05 us) is faster than pinned H2D (3.26 us). No real end-to-end pageable copy beats a pinned one. Pageable H2D at 1.5 MiB (24.4 GB/s) also looks too good against 12 GB/s at 12 MiB and above.
- Pageable D2H is the opposite: the call blocks, so e1 is recorded after the CPU finished the staging copy, and the window includes host time (8 KiB takes 28.9 us versus 2.8 us pinned).
- So the two directions are not measured the same way. For pageable memory, time with the host clock around call + stream sync. Report these rows as "GPU-event time", and only trust the 12 MiB and larger pageable rows (12 to 13 GB/s H2D, 11.9 GB/s D2H) as throughput. Confidence: medium-high on the cause.

**MISLEADING-2. Small pinned copies in `pcie_time` are not a latency a CPU thread sees.** 8 KiB takes 3.3 us here, but the real hand-off (`roundtrip`) is 113 us. The event window covers only the GPU-side DMA, because the WDDM driver submits e0, the copy and e1 together. A fit to run 2 (8 KiB 3.26 us, 64 KiB 5.44 us, 1.5 MiB 62.7 us) gives about 3 us fixed cost plus size / 26.3 GB/s. That is the DMA setup cost. The 2.5 GB/s at 8 KiB is meaningless as a "bandwidth". Label the small rows "GPU-side copy time". The GPU event tick is 32 ns (all small values are multiples of 0.032 us), so rate quantisation is visible at 8 KiB (p90 of exactly 4.0000 GB/s).

**MISLEADING-3. `gpu_read` and `gpu_d2d` include the launch gap.** Lines 501-504, 513-516. e0 is recorded, then the kernel is queued. Any delay before the kernel starts (tens of us on WDDM) is inside the window. At 2.26 ms per pass that is up to 1-2%. It makes the GB/s slightly low, not high. Fine for a ceiling, but say so. Also, `gpu_d2d` uses `cuMemcpyDtoDAsync`, which may run on a copy engine rather than the SMs. It is "the driver's D2D copy", not a kernel copy bandwidth.

**MISLEADING-4. `launch_back_to_back` is a saturation rate, not a launch cost.** Lines 590-599. 2.05 us per empty kernel is whichever is slower: the host submit path or the GPU front end. Run 1 gave 4.58 us with a busy CPU and run 2 gave 2.05 us, which points to the host side. Name it "throughput of back-to-back empty launches". The graph/stream-capture alternative is not measured.

**MISLEADING-5. `roundtrip` and `launch_and_wait` use spin-wait sync.** The primary context is retained with default flags (auto schedule) and the events have no blocking-sync flag, so `cuStreamSynchronize` spins. An engine whose CPU threads are all busy computing will not get this latency. Say "spin sync, idle CPU". The tests also run while no other CPU work is running, which the real engine will not have.

**MISLEADING-6. The theoretical peaks in the comments are assumed.**
- RAM 57.6 GB/s assumes DDR4-3600 is really running at 3600 and FCLK 1800. The probe never reads the DRAM speed, channel count or FCLK. If XMP is off and the kit runs at 3200, the peak is 51.2 GB/s and 46 GB/s is 90%. Log it (SMBIOS configured speed, or a WMI query).
- VRAM 504 GB/s assumes memory clock 10501 MHz. Run 2 NVML shows 10251 MHz while the CUDA load is active (P2). That gives 10251 x 2 x 192 / 8 = 492 GB/s. See section 2.

**NIT-1.** `stats()` for `pcie_rate` uses index `(n-1)*0.5+0.5` on the time list. The rate median therefore comes from the upper middle time, which is the lower middle rate. Difference is below the noise.

**NIT-2.** All buffers are filled with constant bytes (lines 178, 478, 530, 532). DRAM and GDDR6X power and signal activity depend on the data, and some memory paths compress. Real weights are near random. Fill with a cheap random pattern. Low risk, cheap to fix.

**NIT-3.** The `sink` field is 0 in run 2 (no CPU test ran) and nothing checks that the GPU kernel did the work. Add a one-off check (for example, run it once on a known pattern with the guard value changed). The XOR guard design (kernels.cu lines 22-24) is sound: the compiler cannot prove `r` never equals 0x5eed1234, so the loads stay. The RAM loop is safe because its sum goes to `g_sink`.

**NIT-4.** The kernel covers every element exactly once (checked: both loops, `n` = 2^26 vectors, stride 94,208). Read grid is 8 blocks per SM. Enough loads are in flight for the 475 GB/s seen. PTX is built for `compute_75` (tools/make_ptx.sh), then JIT-compiled to sm_89 at start-up. This is not tuned for Ada, but the result is already 94-97% of peak, so no change is needed.

## 2. Numbers that look off, and why

| Number | Against paper | Explanation | Confidence | How to settle |
|---|---|---|---|---|
| RAM peak 43-46 GB/s (run 1) | 57.6 theoretical, 75-80% | (a) Peak may not be 57.6 (see MISLEADING-6). (b) DRAM never reaches 100%: refresh and page misses cost 10-15%. (c) 4 KiB pages: the hardware prefetcher does not cross a page, so streams restart every 4 KiB, and TLB walks add cost. (d) Plain loads, no software prefetch. (e) Busy PC. (f) Spin main thread. | medium | Read the real DRAM speed. Rerun on a quiet PC. Repeat with large pages (needs the lock-memory privilege). Compare to a known tool's number on the same PC. |
| One CCD tops out near 37 GB/s; two CCDs give only about +20% | CCD-to-IO-die link is 32 B/clk at FCLK, nominally about 57.6 GB/s | The per-CCD limit is below the link figure, and the DRAM side limits the two-CCD total. Both are consistent with the 77% total. | medium-low | Check FCLK and DRAM speed. Try 2 threads on the same CCD vs different CCDs on a quiet PC (run 1: 30.0 vs 30.5, i.e. no CCD effect at 2 threads, so it is the per-core limit there). |
| 1-thread 20.1 vs 28.6 GB/s | same core type | BUG-1. | medium-low | Per-core scan. |
| SMT (24 threads) adds nothing | expected | The loop is memory-bound. One thread per core already saturates. Also BUG-2. | high | none needed |
| `gpu_read` 475 GB/s (run 2) | 504 theoretical, 94% | The memory clock during CUDA load is 10251 MHz, not 10501 (GeForce cards drop the memory clock in the P2 state for compute). Peak at that clock = 492 GB/s, so 475 is 96.5%. That is near the practical limit. | medium | `nvidia-smi -q -d CLOCK` shows max memory clock; run a graphics load to see whether P0 gives 10501. Then compare. |
| `gpu_d2d` 450 GB/s (read+write) | 492 | Mixed read/write on GDDR6X has turnaround cost, and the copy engine may be the limit. About 91%. | medium | Write a copy kernel and compare. |
| Run 1 `gpu_read` 229 GB/s, `gpu_d2d` 270, huge spread | 475 / 450 in run 2 | Cold card: run 2 `gpu_state` shows P8, SM 210 MHz, mem 405 MHz before warm-up, and 2805 / 10251 MHz after 2 s of reads. The old 5-iteration warm-up (about 25 ms) was too short. The current 2 s time-based warm-up fixed it (run 2 min 330 is one outlier of 20, p10 is 473.8). | high | already shown by `gpu_state` lines |
| PCIe pinned 26.3 GB/s (run 2) | 31.5 raw | Protocol overhead. Each TLP carries a 128-byte or 256-byte payload with about 24 bytes of header and framing, plus flow-control and ACK traffic. 128 B gives about 84% of 31.5 = 26.5 GB/s, which matches the measured 83.5%. The link is Gen4 x16 (NVML in run 2 confirms 4 / 16). | medium-high | Read the PCIe Max Payload Size from the config space. A device or root port set to 256 B would give higher. |
| Run 1 PCIe pinned 21-22 GB/s at large sizes, p10 down to 14 GB/s at 12 MiB | run 2: 26.3, near zero spread | Busy PC (CPU and RAM contention for the DMA reads and writes, GPU also drawing the desktop), and possibly the link or clocks not yet at working level. Run 1 has no `gpu_state` lines. | medium | The run 2 vs run 1 contrast is already strong evidence. Log `gpu_state` and background load around every test. |
| Pageable 12-13 GB/s | pinned 26.3 | Staged copy: one CPU memcpy into the driver buffer, then DMA, with limited overlap. The ceiling is roughly one core of memcpy bandwidth. | medium-high | Time with the host clock; try 2 threads copying separate halves. |
| `roundtrip` 113 us (run 2), 170 us (run 1) | GPU-side parts sum to about 10 us | About 100 us is host and WDDM cost. `launch_and_wait` alone is 29 us. The roundtrip has three submissions and two engine switches (copy engine to compute to copy engine), each needing a WDDM scheduler fence. HAGS is OFF here, which does not help. | medium-low | Time variants: (H2D + wait), (kernel + D2H + wait), (kernel only), (kernel polling a mapped host flag); then HAGS on; then a CUDA graph. |
| `launch_and_wait` 29 us | typical for WDDM | Fine. Min 20.5 us is the floor. | high | none |
| `gpu_state` at "start": P8, PCIe Gen 1 | link is Gen4 | Idle power saving. NVML says Gen 4 once the context exists. So the first copies after an idle period may run on a slower link. The probe does not measure the ramp. | high | M6 below |

## 3. What each test really measures (name check)

- `ram_read` placement `spread_one_per_core`: one thread per core, taking cores alternately from each L3 group. It always includes LP 0 (BUG-1). OK otherwise.
- `ram_read` `one_l3_group_N`: threads confined to one L3 group. On this CPU an L3 group is a CCD. On Zen 2 it would be a CCX (two per CCD), so the name does not mean "one CCD" everywhere.
- `gpu_read`: streaming read of a cold 1 GiB buffer by an all-SM kernel. Not the pattern of expert weights (small, scattered, dequantised). It is a ceiling.
- `gpu_d2d`: the driver's D2D copy, counting read + write (documented in the JSON).
- `pcie_time`: GPU-event time of one isolated, synchronised copy (MISLEADING-1, -2).
- `pcie_rate`: size / that time. Correctly inverted (I checked 8 KiB pinned H2D: 8192 / 3.264 us = 2.5098 GB/s).
- `roundtrip`: host-clock time for H2D, tiny kernel, D2H, sync, with pinned memory, one stream, spin sync, idle CPU. This is the number for one layer's hand-off in the simplest design.
- `background_cpu`: whole-PC busy % over 2 seconds at the start only. It does not cover the tests that follow.

## 4. Missing tests (ranked)

1. **M1. Everything at once.** CPU streaming reads of RAM while a pinned H2D copy runs (both pull from the same DRAM) while a GPU kernel runs. The engine does exactly this. Measure each alone and together. RAM demand alone could be 40 + 26 = 66 GB/s against a 51-57 GB/s peak.
2. **M2. Hand-off latency alternatives, under CPU load.** Zero-copy: the GPU writes a result to mapped pinned host memory and the CPU polls a flag; the CPU writes and a resident kernel polls. Plus CUDA graph launch, blocking vs spin sync, per-hop cost (see section 2), HAGS on/off, and everything repeated while all CPU threads are busy with expert compute. This decides how many us each layer costs.
3. **M3. Expert-sized work.** CPU and GPU bandwidth versus chunk size (256 KB to 64 MB), cold cache, many threads splitting one chunk, with thread fork-join latency (barrier cost across 12 threads per layer). Add a real 4-bit dequantise-and-dot loop (AVX2, no VNNI on Zen 3) to see whether the CPU is memory-bound or compute-bound.
4. **M4. Pinning an existing big RAM buffer.** `cuMemHostRegister` on a multi-GB buffer: time, maximum size Windows allows, and copy speed afterwards. Also write-combined pinned memory, and a kernel reading host memory directly over PCIe (zero-copy bandwidth, with and without CPU load).
5. **M5. Bidirectional and overlapped copies.** H2D and D2H at the same time (full duplex), and copy overlapped with a kernel reading VRAM.
6. **M6. Idle-to-active ramp.** First copy and first kernel after 1, 5 and 30 seconds idle (P8 to P2, PCIe Gen1 to Gen4). Real decoding has gaps.
7. **M7. Sustained runs.** Minutes of full CPU read load and GPU load: clocks, power limit, throttle reasons (NVML throttle reasons, power, temperature are not logged), RAM bandwidth drift. Balanced power plan and boost are also untested.
8. **M8. Large pages for the CPU reads, and memory latency (pointer chase) per CCD.** Shows how much the 4 KiB page restarts cost.
9. **M9. VRAM headroom under WDDM.** `cuMemGetInfo` free memory, the desktop's share, and what happens when over-allocating. Decides how many experts fit on the GPU.
10. **M10. A header line in the output:** CPU name, OS build, GPU driver, CUDA driver version, WDDM/TCC, HAGS, power plan, DRAM speed and channels, binary version. Without it, outputs from other PCs cannot be compared.

## 5. Portability for "any PC"

- **PORTABILITY-1. More than 64 logical processors.** `read_topology` reads only `GroupMask[0]` (line 89) and cache masks without checking `.Group` (line 94). `pin_to` uses `SetThreadAffinityMask`, which works only inside the thread's current group (line 110). Needs `GROUP_AFFINITY`, `SetThreadGroupAffinity`, and group-aware L3 matching. Also LP numbers above 63 are not representable here.
- **PORTABILITY-2. No AVX2.** `read_avx2` is compiled with a target attribute and called with no CPUID check (line 150). On an older CPU it dies with an illegal instruction. Add a check and an SSE2 fallback. AVX-512 is never tried, but a Zen 4 or Intel engine may use it.
- **PORTABILITY-3. Intel hybrid (P/E cores).** `EfficiencyClass` is ignored. The `spread` list mixes P and E cores in enumeration order, so "N threads" means different things per row. E-cores share an L2 cluster and have no SMT. Report core class, run P-only, E-only and mixed rows. Also consider Windows power throttling (EcoQoS) for the process.
- **PORTABILITY-4. Linux topology is a stub (lines 101-104).** Each logical CPU is treated as its own core and all share L3 group 0. So `spread_one_per_core` would place threads on SMT siblings and the output would be mislabelled. Read `thread_siblings_list` and `cache/index3/shared_cpu_list`. Also use `sched_getaffinity` for the allowed CPUs (containers, cpusets). Linux gets transparent huge pages for a 1 GiB `aligned_alloc`, Windows gets 4 KiB pages, so results are not comparable across OS without noting it. `background_cpu` is not implemented on Linux.
- **PORTABILITY-5. NUMA and multi-socket.** The buffer is first-touched by one thread, so on a NUMA machine all pages sit on one node and the other node's threads measure remote access. No node handling on either OS.
- **PORTABILITY-6. No NVIDIA GPU.** A missing `nvcuda.dll` is handled (line 435), but `cuInit` failing with a driver present, no device, or too little VRAM goes through `CK`, which calls `exit(2)` (lines 326-335) and loses the `done` line. Handle errors per test. The two 1 GiB buffers plus pinned memory also fail on a 4 GB card. AMD and Intel GPUs, and Apple, are not covered at all.
- **PORTABILITY-7. CUDA vs NVML device order.** CUDA device 0 (fastest first by default, affected by `CUDA_VISIBLE_DEVICES`) and NVML index 0 (PCI order) can differ on multi-GPU PCs. The comment at line 387 admits this. Match them by PCI bus ID (`cuDeviceGetAttribute` bus/device/domain, then `nvmlDeviceGetHandleByPciBusId_v2`). Also try both the System32 and the older NVSMI path for `nvml.dll`.
- **PORTABILITY-8. Old GPUs and drivers.** The PTX is `.version 8.0`, `.target sm_75` (kernels_ptx.h lines 11-12). Pascal and older GPUs, and drivers older than about 525, fail `cuModuleLoadData` and exit. Build a second PTX with a lower target.
- **PORTABILITY-9. Non-x86.** `immintrin.h` does not compile on Arm (Snapdragon X, Apple). Needs NEON paths. Apple also has no thread pinning.
- **PORTABILITY-10. WDDM-specific results.** The latency numbers depend on WDDM, HAGS off, and driver version. On Linux or TCC they will look different. The header line (M10) must record these.
