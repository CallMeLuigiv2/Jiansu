# E15c-diag: the one step that needs administrator rights. Run it only if the owner agrees.
# Run it BEFORE turning hardware GPU scheduling on: the open questions are about HAGS off.
#
# What it settles (E15c-diag's "Still open" rows that need a kernel trace):
#   1. Why LP 0's round trip is 17.9 us just after idle and 22.5 to 23.7 us later:
#      how long the GPU driver's interrupt and DPC handlers take, slice by slice.
#   2. The rule that places the CUDA driver's callback thread (ideal LP 15 lands on 14,
#      11 on 8, 22 on 20): context-switch and ready-thread events.
#   3. The second interrupt stream on one other LP: are they inter-processor interrupts
#      (IPI events), and do they wake the System thread that runs per piece of GPU work?
#   4. That System thread's module: its start address against the loaded drivers.
#
# How: start an xperf kernel trace, run four probes (about 2 minutes in all), stop the
# trace, and write the DPC/ISR summary. Run from an ELEVATED PowerShell, in the jiansu
# folder, with the PC as idle as you can make it.
#
# Privacy: an .etl kernel trace names every process running on the PC. It is written
# OUTSIDE the repository ($env:USERPROFILE\jiansu-traces) and must never be committed.
# Only numbers taken from it go into the notebook.

$ErrorActionPreference = "Stop"
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) { throw "Not elevated: open PowerShell with 'Run as administrator' and try again." }
if (-not (Test-Path .\build\lp0_poll.exe)) { throw "Run this from the jiansu folder (build\lp0_poll.exe not found)." }
$xperf = "C:\Program Files (x86)\Windows Kits\10\Windows Performance Toolkit\xperf.exe"
if (-not (Test-Path $xperf)) { throw "xperf not found (Windows Performance Toolkit)." }
$out = Join-Path $env:USERPROFILE "jiansu-traces"
New-Item -ItemType Directory -Force $out | Out-Null

# One probe: its JSON lines to a file, and a time mark before and after (to line up with the trace).
function Invoke-Probe([string]$name, [string]$exe, [string[]]$probeArgs) {
    "$(Get-Date -Format o) start $name" | Add-Content "$out\marks.txt"
    Write-Host "running $name ..."
    & $exe @probeArgs | Set-Content -Encoding ascii "$out\$name.jsonl"
    "$(Get-Date -Format o) end $name exit=$LASTEXITCODE" | Add-Content "$out\marks.txt"
    Start-Sleep -Seconds 3
}

Remove-Item "$out\marks.txt" -ErrorAction SilentlyContinue
# 1 MiB buffers, at most 512 of them in memory; events go to the file as they come.
& $xperf -on PROC_THREAD+LOADER+INTERRUPT+DPC+CSWITCH+DISPATCHER+IPI+IDLE_STATES `
    -BufferSize 1024 -MinBuffers 128 -MaxBuffers 512 -f "$out\kernel.etl"
if ($LASTEXITCODE -ne 0) { throw "xperf could not start the trace (exit $LASTEXITCODE)." }
try {
    Start-Sleep -Seconds 3
    Invoke-Probe "lp0-idle-trace" .\build\lp0_poll.exe @("--idle-trace")
    Invoke-Probe "who-wakes" .\build\who_wakes.exe @()
    Invoke-Probe "tails-base" .\build\e15c_diag.exe @("--only-b", "--variants", "base", "--cells", "hf,mg",
                                                      "--tokens", "200", "--noise", "12h")
    Invoke-Probe "callback-ideal-14" .\build\e15c_diag.exe @("--only-b", "--variants", "callback_ideal_14",
                                                             "--cells", "hf", "--tokens", "200", "--noise", "24")
}
finally {
    & $xperf -d "$out\trace.etl"
}
& $xperf -i "$out\trace.etl" -o "$out\dpcisr.txt" -a dpcisr
Write-Host "Done. Trace and summaries are in $out (not in the repo). Tell Claude it is done."
