#!/bin/sh
# E15d, third pass (same boot): two follow-ups to anomalies found in the first two.
# 1. Copy-in pauses of 1.199 to 1.201 ms beside another context's 2.8 ms frames: a GPU time slice?
#    Frames of 2, 4, 16 and 32 reads (~0.3 to ~4.7 ms of GPU work each) beside kg, 1000 tokens each.
#    A fixed slice predicts pauses of min(frame work, slice).
# 2. Whole-machine freezes of about 1.7 ms (gap_watch): does each TPM command cause one?
#    gap_watch on the probe's LPs while tpm_poke asks the TPM for 8 random bytes every 3 s.
cd "$(dirname "$0")/../.." || exit 1
R=results/E15d
X=./build/e15c_diag.exe
run() { name=$1; shift; echo "$(date +%T) $name: $*"; timeout 900 "$@" > $R/$name.jsonl 2> $R/$name.err || { echo "FAILED $name (exit $?)"; }; }
# Run by hand before the rest (00:46:11 and 00:49:54), recorded here: the stall watcher under the
# noise run's load (12 heavy threads), then 10 minutes without load.
# ./build/gap_watch.exe --seconds 180 --noise 12 > $R/gap-watch-noise12.jsonl 2> $R/gap-watch-noise12.err
# ./build/gap_watch.exe --seconds 600 --noise 0 > $R/gap-watch-quiet.jsonl 2> $R/gap-watch-quiet.err
run g-slice $X --only-b --variants base --cells kg --gpu-noise 2,4,16,32 --tokens 1000
# 2: the watcher and the TPM requests together (no background load)
echo "$(date +%T) gap-watch-tpm + tpm-poke"
./build/gap_watch.exe --seconds 135 --noise 0 > $R/gap-watch-tpm.jsonl 2> $R/gap-watch-tpm.err &
./build/tpm_poke.exe --count 40 --every-ms 3000 --first-ms 5000 > $R/tpm-poke.jsonl 2> $R/tpm-poke.err
wait
echo "$(date +%T) all done"
