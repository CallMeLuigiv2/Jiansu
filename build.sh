#!/bin/sh
# Builds the probes in build/ with any C++20 compiler (clang++ or g++):
#   e15a          RAM, GPU memory, PCIe, contention, hand-off cost (E15a)
#   e15c          CPU-GPU hand-off mechanisms and transports (E15c)
#   memops_check  can the GPU wait on the CPU without the driver (E15c, first piece)
# The GPU kernels are PTX inside bench/kernels_ptx.h (remake with tools/make_ptx.sh).
set -e
cd "$(dirname "$0")"
mkdir -p build
CXX=${CXX:-clang++}
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) EXE=.exe; LIBS="-static" ;;
  *) EXE=; LIBS="-ldl -lpthread" ;;
esac
for p in e15a e15c memops_check; do
  $CXX -O2 -std=c++20 -Wall -Wextra -o "build/$p$EXE" "bench/$p.cpp" $LIBS
  echo "built build/$p$EXE"
done
