# E15c-hags: the kernel trace with hardware GPU scheduling (HAGS) ON. Run it only if the owner agrees.
#
# What it is for (E15c-hags' unexplained results):
#   1. With HAGS on, a stream write or wait that follows another operation in the same stream takes
#      about 24 us, with about one GPU interrupt and two DPCs on LP 0 each (wait_anatomy, W3). Which
#      driver's handler and DPCs run, does any thread run, and does the GPU's next step follow them?
#   2. With HAGS on, every enqueue call (a kernel launch, a copy, a stream write) costs about 5 us
#      more than with HAGS off (enqueue_cost). Does each call go through the kernel (a system call),
#      and which one?
#
# How: two short xperf kernel traces. Trace A (no system calls) runs wait_anatomy and who_wakes,
# about 3.5 minutes. Trace B adds system-call events and runs only enqueue_cost (a few seconds),
# because system-call events from the whole PC fill a trace fast. Run from an ELEVATED PowerShell,
# in the jiansu folder, with the PC as idle as you can make it, and Task Manager closed.
#
# Privacy: an .etl kernel trace names every process running on the PC. It is written OUTSIDE the
# repository ($env:USERPROFILE\jiansu-traces\hags) and must never be committed. Only numbers taken
# from it go into the notebook.

$ErrorActionPreference = "Stop"
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) { throw "Not elevated: open PowerShell with 'Run as administrator' and try again." }
if (-not (Test-Path .\build\wait_anatomy.exe)) { throw "Run this from the jiansu folder (build\wait_anatomy.exe not found)." }
$hags = (Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Control\GraphicsDrivers" -Name HwSchMode -ErrorAction SilentlyContinue).HwSchMode
if ($hags -ne 2) { throw "Hardware GPU scheduling is not on (HwSchMode = $hags). This trace is for HAGS on." }
if (Get-Process Taskmgr -ErrorAction SilentlyContinue) { throw "Task Manager is open: close it first (it reads the GPU every second)." }
$xperf = "C:\Program Files (x86)\Windows Kits\10\Windows Performance Toolkit\xperf.exe"
if (-not (Test-Path $xperf)) { throw "xperf not found (Windows Performance Toolkit)." }
$out = Join-Path $env:USERPROFILE "jiansu-traces\hags"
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

# Trace A: 1 MiB buffers, at most 512 of them in memory; events go to the file as they come.
"$(Get-Date -Format o) trace A on" | Add-Content "$out\marks.txt"
& $xperf -on PROC_THREAD+LOADER+INTERRUPT+DPC+CSWITCH+DISPATCHER+IPI+IDLE_STATES `
    -BufferSize 1024 -MinBuffers 128 -MaxBuffers 512 -f "$out\kernel-a.etl"
if ($LASTEXITCODE -ne 0) { throw "xperf could not start trace A (exit $LASTEXITCODE)." }
try {
    Start-Sleep -Seconds 3
    Invoke-Probe "wait-anatomy" .\build\wait_anatomy.exe @()
    Invoke-Probe "who-wakes" .\build\who_wakes.exe @()
}
finally {
    & $xperf -d "$out\trace-a.etl"
}

# Trace B: the same events plus system calls, for the enqueue costs only.
"$(Get-Date -Format o) trace B on" | Add-Content "$out\marks.txt"
& $xperf -on PROC_THREAD+LOADER+INTERRUPT+DPC+CSWITCH+DISPATCHER+SYSCALL `
    -BufferSize 1024 -MinBuffers 128 -MaxBuffers 512 -f "$out\kernel-b.etl"
if ($LASTEXITCODE -ne 0) { throw "xperf could not start trace B (exit $LASTEXITCODE)." }
try {
    Start-Sleep -Seconds 2
    Invoke-Probe "enqueue-cost" .\build\enqueue_cost.exe @()
}
finally {
    & $xperf -d "$out\trace-b.etl"
}
& $xperf -i "$out\trace-a.etl" -o "$out\dpcisr-a.txt" -a dpcisr
Write-Host "Done. Traces and summaries are in $out (not in the repo). Tell Claude it is done."
