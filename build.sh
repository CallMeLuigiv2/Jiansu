#!/bin/sh
# Builds build/e15a(.exe) from bench/e15a.cpp with any C++20 compiler (clang++ or g++).
# The GPU kernels are PTX inside bench/kernels_ptx.h (remake with tools/make_ptx.sh).
set -e
cd "$(dirname "$0")"
mkdir -p build
CXX=${CXX:-clang++}
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) OUT=build/e15a.exe; LIBS="-static" ;;
  *) OUT=build/e15a; LIBS="-ldl -lpthread" ;;
esac
$CXX -O2 -std=c++20 -Wall -Wextra -o "$OUT" bench/e15a.cpp $LIBS
echo "built $OUT"
