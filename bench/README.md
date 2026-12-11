# bench

`e15a.cpp` is the probe of experiment E15a: what a PC's RAM, GPU memory and
PCIe link really do. No model is loaded. Results and what they mean are in
`docs/LAB-NOTEBOOK.md`.

## Run

```sh
sh build.sh                 # any C++20 compiler; on Windows, llvm-mingw clang++
./build/e15a.exe > out.jsonl   # about 35 seconds; --ram-only or --gpu-only for half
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
of `e15a.cpp` lists every test.

## Change the GPU kernels

Edit `kernels.cu`, then run `sh tools/make_ptx.sh` where `nvcc` is installed
(any OS; this repository's PTX was made with CUDA 12.0 in WSL). It targets
`compute_75` (Turing, 2018) and newer.
