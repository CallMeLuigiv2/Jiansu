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

**State (2026-12-11):** step 2 works, as experiment E15a (`bench/`): RAM,
GPU memory, PCIe copies, RAM shared between CPU and copies, and CPU-GPU
hand-off cost, measured on the first PC. Results: `docs/LAB-NOTEBOOK.md`.

| Here | What |
|---|---|
| `docs/research/` | How existing tools probe and tune (R10), with its check |
| `bench/` | The E15a probe: source, build, how to run it |
| `results/` | Raw output of every run, one JSON object per line |
| `docs/LAB-NOTEBOOK.md` | Experiments run with this repository's code |
| `docs/reviews/` | Reviews of the code by a second model |

## Licence

MIT, see `LICENSE`.
