#!/bin/sh
# E15d: the hand-off rebuilt without stream writes, side-by-side layers, copies beside a kernel.
# Hardware GPU scheduling ON (HwSchMode 2). No model is loaded. Sequential.
cd "$(dirname "$0")/../.." || exit 1   # the jiansu folder
R=results/E15d
mkdir -p $R
X=./build/e15c_diag.exe
run() { name=$1; shift; echo "$(date +%T) $name: $*"; timeout 900 "$@" > $R/$name.jsonl 2> $R/$name.err || { echo "FAILED $name (exit $?)"; }; }
# in turns: the old hand-offs beside the new ones; then side by side
run b-quiet $X --only-b --variants base,high_priority --cells ds,mg,km,kg,fm,fg,dss,mgs,kgs,fgs --tokens 500
run b-noise $X --only-b --variants base,high_priority --cells ds,mg,kg,fg,dss,kgs,fgs --tokens 400 --noise 8,24,6h,12h
# a second program drawing frames: does a GPU-side polling wait hold it back?
for c in idle ds mg kg fg kgs; do for gn in 1 8; do run g-$c-$gn $X --only-b --variants base --cells $c --gpu-noise $gn --tokens 300; done; done
for r in 1 2 3; do run wait-anatomy-rep$r ./build/wait_anatomy.exe; done
run concur ./build/concur_check.exe
# the quiet cells again, to see how much a second run moves
run b-quiet-rep2 $X --only-b --variants base --cells ds,mg,kg,fg,dss,mgs,kgs,fgs --tokens 500
echo "$(date +%T) all done"
