#!/bin/sh
# Builds the probes in build/ with any C++20 compiler (clang++ or g++):
#   e15a          RAM, GPU memory, PCIe, contention, hand-off cost (E15a)
#   e15c          CPU-GPU hand-off mechanisms and transports (E15c)
#   e15c_diag     why: LP 0, the copy engines, the slow tokens (E15c-diag)
#   lp0_poll      the LP 0 intervention: round trips without the GPU queue (E15c-diag)
#   concur_check  do two streams run side by side? by how the work is handed over (E15c-diag)
#   enqueue_cost  the CPU cost of queuing each kind of GPU operation (E15c-diag)
#   who_wakes     which thread Windows wakes for each GPU completion (E15c-diag)
#   memops_check  can the GPU wait on the CPU without the driver (E15c, first piece)
#   wait_anatomy  what a GPU-side wait on host memory costs, and why (E15c-hags, E15d)
#   gap_watch     when the OS stops a pinned thread, with the clock time (E15d; CPU only)
#   tpm_poke      one read-only TPM command at known times (E15d; Windows only)
# The GPU kernels are PTX inside bench/kernels_ptx.h (remake with tools/make_ptx.sh).
set -e
cd "$(dirname "$0")"
mkdir -p build
CXX=${CXX:-clang++}
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) EXE=.exe; LIBS="-static"; WINONLY=tpm_poke ;;
  *) EXE=; LIBS="-ldl -lpthread"; WINONLY= ;;
esac
for p in e15a e15c e15c_diag lp0_poll concur_check enqueue_cost who_wakes memops_check wait_anatomy gap_watch $WINONLY; do
  $CXX -O2 -std=c++20 -Wall -Wextra -o "build/$p$EXE" "bench/$p.cpp" $LIBS
  echo "built build/$p$EXE"
done
