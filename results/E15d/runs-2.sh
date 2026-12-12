#!/bin/sh
# E15d, second pass (same boot, right after runs.sh):
# - concur_check again: the first pass ran the version that cleared only the marker's first word
#   between cases (recheck finding); this one clears the whole 8 KiB marker.
# - b-noise's high_priority variant under 12h stopped in its driver_sync+side cell ("worker threads
#   did not finish in 300 ms"; the three cells after it never ran). The same variant and load, three
#   times, with the error now naming the dispatcher's largest gap and each worker's state.
cd "$(dirname "$0")/../.." || exit 1
R=results/E15d
X=./build/e15c_diag.exe
run() { name=$1; shift; echo "$(date +%T) $name: $*"; timeout 900 "$@" > $R/$name.jsonl 2> $R/$name.err || { echo "FAILED $name (exit $?)"; }; }
run concur ./build/concur_check.exe
for r in 1 2 3; do run b-noise-hp12h-rep$r $X --only-b --variants high_priority --cells ds,mg,kg,fg,dss,kgs,fgs --tokens 400 --noise 12h; done
echo "$(date +%T) all done"
