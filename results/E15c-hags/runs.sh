#!/bin/sh
# E15c-hags: E15c-diag's final pass and cause tests, unchanged, with hardware GPU scheduling ON.
# Same file names as results/E15c-diag/ so the same tools read both. Sequential.
cd "$(dirname "$0")/../.." || exit 1   # the jiansu folder
R=results/E15c-hags
mkdir -p $R
X=./build/e15c_diag.exe
run() { name=$1; shift; echo "$(date +%T) $name: $*"; timeout 900 "$@" > $R/$name.jsonl 2> $R/$name.err || { echo "FAILED $name (exit $?)"; }; }
run final-a   $X --only-a
run final-a2  $X --only-a2
run final-c   $X --only-c
run final-b-quiet $X --only-b --variants base,high_priority,six_workers --cells mg,mb,hf,ds,ce --tokens 500
run final-b-noise $X --only-b --variants base,high_priority --cells mg,mb,hf,ds --tokens 400 --noise 8,24,6h,12h
run final-b-confine $X --only-b --variants confine_callback --cells hf --tokens 400 --noise 0,8,24,6h,12h
run final-b-nvml1 $X --only-b --variants base --cells mg,hf,ds --tokens 400 --noise 12h,12h --nvml-every 1
run final-b-nvml0 $X --only-b --variants base --cells mg,hf,ds --tokens 400 --noise 12h,12h --nvml-every 0
run final-b-nvml25 $X --only-b --variants base --cells mg,hf,ds --tokens 400 --noise 12h,12h --nvml-every 25
for c in idle mg ds bigk; do for gn in 1 8; do run final-g-$c-$gn $X --only-b --variants base --cells $c --gpu-noise $gn --tokens 300; done; done
run final-e   $X --only-e
run final-f   $X --only-f
run final-h   ./build/lp0_poll.exe
run final-h-idle ./build/lp0_poll.exe --idle-trace
run final-i   ./build/concur_check.exe
CUDA_MODULE_LOADING=EAGER; export CUDA_MODULE_LOADING; run final-i-eager ./build/concur_check.exe; unset CUDA_MODULE_LOADING
run final-j   ./build/enqueue_cost.exe
run final-k   ./build/who_wakes.exe
run final-k-rep2 ./build/who_wakes.exe
run final-k-rep3 ./build/who_wakes.exe
for v in callback_ideal_14 callback_ideal_15 callback_ideal_3 high_priority_callback_ideal_14 high_priority_callback_ideal_15; do
  run final-b-$v $X --only-b --variants $v --cells hf --tokens 400 --noise 0,24,12h
done
run final-h-idle-rep2 ./build/lp0_poll.exe --idle-trace
echo "$(date +%T) all done"
# Later, on the same boot, after a smoke run and a code review of the new probe:
#   for r in 1 2 3; do ./build/wait_anatomy.exe > results/E15c-hags/wait-anatomy-rep$r.jsonl 2> results/E15c-hags/wait-anatomy-rep$r.err; done
