# bench

Three probes. No model is loaded by any of them. Results and what they mean are
in `docs/LAB-NOTEBOOK.md`.

| Program | Experiment | What it measures | Time |
|---|---|---|---|
| `e15a.cpp` | E15a | What a PC's RAM, GPU memory and PCIe link really do, and RAM shared between the CPU and copies | about 35 s |
| `memops_check.cpp` | E15c, first piece | Whether the GPU can wait on a flag the CPU writes, without the driver (CUDA stream memory operations) | about 2 s |
| `e15c.cpp` | E15c | What a CPU-GPU hand-off costs per layer, for five ways to signal and two ways to move the data | about 25 s |

`probe_common.h` holds what the newer probes share (driver loading, timing,
topology, NVML). `e15a.cpp` still has its own copies.

## Run

```sh
sh build.sh                     # any C++20 compiler; on Windows, llvm-mingw clang++
./build/e15a.exe > out.jsonl    # --ram-only or --gpu-only for half
./build/e15c.exe > out.jsonl
```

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
