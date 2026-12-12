# bench

Ten probes. No model is loaded by any of them. Results and what they mean are
in `docs/LAB-NOTEBOOK.md`.

| Program | Experiment | What it measures | Time |
|---|---|---|---|
| `e15a.cpp` | E15a | What a PC's RAM, GPU memory and PCIe link really do, and RAM shared between the CPU and copies | about 35 s |
| `memops_check.cpp` | E15c, first piece | Whether the GPU can wait on a flag the CPU writes, without the driver (CUDA stream memory operations) | about 2 s |
| `e15c.cpp` | E15c | What a CPU-GPU hand-off costs per layer, for five ways to signal and two ways to move the data | about 25 s |
| `e15c_diag.cpp` | E15c-diag | Every layer of E15c's simulated token timed, slow tokens given causes; LP 0's interrupt counters; engine chains; power states; a second stream. `--only-a`, `--only-a2`, `--only-b`, `--only-c`, `--only-e`, `--only-f` pick one part; `--test-stall-ms N` sleeps N ms in one CPU layer once (checks the stall records) | 15 s to 2 min per part |
| `lp0_poll.cpp` | E15c-diag | The round trip without the GPU's command queue (a kernel polls host memory), per LP; `--idle-trace` for LP 0 from an idle GPU | about 30 s |
| `concur_check.cpp` | E15c-diag, E15d | Does work in a second stream (or a second context) run beside the first stream's? On the GPU's clock; since version 5 also copies beside a 50 ms kernel, on the CPU's clock | about 15 s |
| `enqueue_cost.cpp` | E15c-diag | What queuing each kind of GPU operation, and each kind of layer, costs the CPU | about 1 s |
| `who_wakes.cpp` | E15c-diag | Which threads on the PC run for each kind of GPU work (the system's process list), with per-LP interrupts and DPCs. Prints only Windows' own process names | about 30 s |
| `wait_anatomy.cpp` | E15c-hags | One GPU-side wait or write through the command queue taken apart: answer time against the delay before the CPU writes (W1), operations that never block (W2), trains timed step by step by a watcher thread (W3), a polling kernel for reference; LP 0's interrupts and DPCs per operation; since version 4 a wait followed by a kernel (W1b) and trains with event records and inside CUDA graphs | about 30 s |
| `gap_watch.cpp` | E15d | When does Windows stop a pinned, high-priority thread? One spins on each chosen LP and records every gap over 0.2 ms with the clock time; optional background load. CPU only | `--seconds`, default 180 |
| `tpm_poke.cpp` | E15d | Asks the TPM for 8 random bytes (read-only) at known times, to line up with `gap_watch` | `--count` x `--every-ms`, default 2 min |

`probe_common.h` holds what the newer probes share (driver loading, timing,
topology, NVML). `e15a.cpp` still has its own copies.

## Run

```sh
sh build.sh                     # any C++20 compiler; on Windows, llvm-mingw clang++
./build/e15a.exe > out.jsonl    # --ram-only or --gpu-only for half
./build/e15c.exe > out.jsonl
./build/e15c_diag.exe --only-b --cells mg,hf --tokens 200 > out.jsonl   # see the top of e15c_diag.cpp
python tools/e15c_diag_tables.py   # the E15c-diag tables, from results/E15c-diag/final-*
python tools/hags_compare.py        # E15c-diag (HAGS off) beside E15c-hags (HAGS on)
./build/wait_anatomy.exe > out.jsonl
python tools/e15d_tables.py         # the E15d tables, from results/E15d/
./build/gap_watch.exe --seconds 60 > out.jsonl
```

The kernel trace (E15c-trace) needs an elevated PowerShell and the Windows
Performance Toolkit: `tools/admin_trace.ps1` (HAGS off) and
`tools/admin_trace_hags.ps1` (HAGS on) write the trace outside the
repository, because it names every process on the PC. `tools/admin_trace/*.py`
read xperf's text dump of it (`xperf -i trace.etl -o dump.txt -a dumper -range
T1 T2`, times in microseconds); their output is in `results/E15c-trace/`.

It needs a CPU with AVX2 and, for the GPU half, an NVIDIA driver. Nothing else:
the probe loads the driver itself (`nvcuda.dll` / `libcuda.so.1`) and carries
its GPU kernels as PTX text (`kernels_ptx.h`), which the driver compiles for
the card at start-up. No CUDA toolkit is needed to run it.

Close what you can first. The probe records how busy the PC was
(`background_cpu`) and the GPU's state at each stage (`gpu_state`), so a noisy
run shows itself.

## Output

One JSON object per line. Every measured line has `test`, its settings, `unit`,
and `median`, `min`, `max`, `p10`, `p90`, `trials` (nearest-rank percentiles).
GB/s means 10^9 bytes per second; us means microseconds. The comment at the top
of each program lists its tests.

## Change the GPU kernels

Edit `kernels.cu`, then run `sh tools/make_ptx.sh` where `nvcc` is installed
(any OS; this repository's PTX was made with CUDA 12.0 in WSL). It targets
`compute_75` (Turing, 2018) and newer.
