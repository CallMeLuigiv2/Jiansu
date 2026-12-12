# E15c-diag: the one step that needs administrator rights. Run it only if the owner agrees.
#
# What it settles (the three items E15c-diag could not settle without a kernel trace):
#   1. How long the GPU driver's interrupt and DPC handlers take, by GPU state
#      (LP 0's round trip is 18 us at 2,490 MHz but 22.5 us at 2,805 MHz).
#   2. Which thread takes a pinned thread's processor in a slow token.
#   3. Why the driver's host-function thread lands on LP 8 more than on other workers' LPs.
#
# How: start an xperf kernel trace (interrupts, DPCs, context switches, ready-thread events),
# run two probes for about 40 s in all, stop the trace, and write the DPC/ISR summary.
# Run from an ELEVATED PowerShell, in the jiansu folder, with the PC idle.
#
# Privacy: an .etl kernel trace names every process running on the PC. It is written OUTSIDE
# the repository ($env:USERPROFILE\jiansu-traces) and must never be committed. Only numbers
# taken from it go into the notebook.

$ErrorActionPreference = "Stop"
$xperf = "C:\Program Files (x86)\Windows Kits\10\Windows Performance Toolkit\xperf.exe"
$out = Join-Path $env:USERPROFILE "jiansu-traces"
New-Item -ItemType Directory -Force $out | Out-Null

& $xperf -on PROC_THREAD+LOADER+INTERRUPT+DPC+CSWITCH+DISPATCHER -BufferSize 1024 -MinBuffers 256 -MaxBuffers 2048 -f "$out\kernel.etl"
try {
    & .\build\lp0_poll.exe --idle-trace > "$out\lp0-idle-trace.jsonl"
    & .\build\e15c_diag.exe --only-b --variants base --cells hf,mg --tokens 200 --noise 12h > "$out\tails.jsonl"
}
finally {
    & $xperf -d "$out\trace.etl"
}
& $xperf -i "$out\trace.etl" -o "$out\dpcisr.txt" -a dpcisr
Write-Host "Done. Trace and summaries are in $out (not in the repo)."
