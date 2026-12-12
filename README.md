# Jiansu

The probe. It runs first on any PC, before anything else:

1. **Read** the hardware: CPU features and cores, RAM, GPU memory, the PCIe link.
2. **Measure** what they really do: RAM bandwidth, GPU memory bandwidth, PCIe
   copy speed and latency, kernel launch cost.
3. **Read** the model file's header and work out the speed ceiling and a
   starting placement for this PC.
4. **Tune** the engine with short real runs.
5. **Write** `profile.json` (for programs and AI agents), a plain report (for
   people) and `AGENTS.md` (how an agent should use the profile).

A benchmark app shows the same numbers and lets people share them.

**State (2026-12-12):** step 2 works, as two experiments (`bench/`), measured
on the first PC. E15a: RAM, GPU memory, PCIe copies, RAM shared between CPU
and copies, and CPU-GPU hand-off cost. E15c: what that hand-off is made of,
and five ways to do it. E15c-diag: why E15c's surprises happen (slow tokens,
logical processor 0, the copy engines, `host_func`). E15c-trace: a Windows
kernel trace (run once with administrator rights) that names the causes.
E15c-hags: the same probes with Windows' hardware GPU scheduling on, and a new
probe that takes one queue operation apart. E15d: the hand-off without the
GPU's queue (fastest, but it takes GPU time from other programs), side-by-side
layers (about 2,300 us per simulated token saved), copies beside a kernel, and
what stops a pinned CPU thread (slow firmware-TPM random-bytes requests stopped
every core for about 1.7 ms). The E15d stall loop (five hours of one setting):
a pinned worker loses its processor for 13 to 65 ms, mostly on one processor,
and a driver wait twice slept about a second. Results: `docs/LAB-NOTEBOOK.md`.

| Here | What |
|---|---|
| `docs/research/` | How existing tools probe and tune (R10), with its check; short research notes for E15c-diag (`R-diag-*`) |
| `bench/` | The probes (E15a, E15c, E15c-diag, E15c-hags, E15d): source, build, how to run them |
| `tools/` | Rebuilding the GPU kernels; summarising the runs (`e15c_diag_tables.py`, `hags_compare.py`, `wait_anatomy_tables.py`, `e15d_tables.py`, `stall_tables.py`); repeating one probe setting to catch rare stalls (`stall_loop.py`); optional admin-only kernel traces (`admin_trace.ps1`, HAGS off; `admin_trace_hags.ps1`, HAGS on) and the scripts that read them (`tools/admin_trace/`) |
| `results/` | Raw output of every run, one JSON object per line |
| `docs/LAB-NOTEBOOK.md` | Experiments run with this repository's code |
| `docs/reviews/` | Reviews of the code by a second model |

## Licence

MIT, see `LICENSE`.
