"""Summarises E15c-diag output (results/E15c-diag/*.jsonl).

    python tools/e15c_diag_summary.py results/E15c-diag/b-1.jsonl [more files]

Prints, per file: the lp0 and a2 windows (interrupts on LP 0), the chains (GPU time per
operation), Parts D, E and F, and for the tail cells the slow tokens and what made each one slow.
A truncated last line (a run stopped with Ctrl-C) is reported and skipped.
"""

import collections
import json
import sys


def main(paths):
    for p in paths:
        rows = []
        with open(p, encoding="utf-8") as f:
            for n, line in enumerate(f, 1):
                if not line.strip():
                    continue
                try:
                    rows.append(json.loads(line))
                except json.JSONDecodeError:
                    print(f"{p}:{n}: not JSON (truncated run?), skipped")
        # analyse() prints cell_off_cpu and cell_lps before the cell's tail_cell line: move them after
        out, held = [], []
        for d in rows:
            if d["test"] in ("cell_off_cpu", "cell_lps"):
                held.append(d)
            elif d["test"] == "tail_cell":
                out.append(d)
                out.extend(held)
                held = []
            else:
                out.append(d)
        rows = out + held
        print(f"\n=== {p}")
        for d in rows:
            t = d["test"]
            if t in ("system", "background_cpu", "gpu_state", "variant", "done"):
                keep = {k: v for k, v in d.items() if k not in ("counters",)}
                print(json.dumps(keep)[:220])
            elif t == "lp0":
                c = d.get("counters") or {}
                lp0 = lambda k: c[k][0] if c else -1
                print(f"lp0 {d['cond']:5} lp={d['cpu_lp']:3} trips/s={d['trips_per_s']:7.0f} "
                      f"median={d['median_us']:5.1f} sm={d.get('sm_mhz_end', '?')} "
                      f"LP0 int/s={lp0('interrupts_per_s'):7.0f} int%={lp0('interrupt_time_pct'):5.1f} "
                      f"dpc/s={lp0('dpcs_queued_per_s'):7.0f}")
            elif t == "a2":
                print(f"a2 {d['cond']:24} ops/s={d['ops_per_s']:8.0f} sm={d['sm_mhz_end']:4} "
                      f"LP0 int/s={d['lp0_interrupts_per_s']:7.0f} int%={d['lp0_interrupt_time_pct']:5.1f} "
                      f"dpc/s={d['lp0_dpcs_per_s']:7.0f} all int/s={d['interrupts_per_s_all_lps']:7.0f}")
            elif t == "chain":
                print(f"chain {d['kind']:22} ops={d['ops']} median us={d['op_us_median']} "
                      f"p90={d['op_us_p90']} per layer: events {d['per_layer_with_events_us']:.1f} "
                      f"/ none {d['per_layer_without_events_us']:.1f}; loop {d['loop_layers_per_s']:.0f} "
                      f"layers/s, int/s all={d['interrupts_per_s_all_lps']:.0f}")
            elif t == "cell_off_cpu":
                print(f"   off-CPU totals: main waiting {d['main_wait_off_cpu_ms_total']} ms, cpu-layer thread "
                      f"{d['cpu_layer_thread_off_cpu_ms_total']} ms, worker late starts {d['worker_late_start_ms_total']} ms")
            elif t in ("noise", "load", "cycles", "gpu_info", "stream2b_setup"):
                print(json.dumps(d))
            elif t == "clock_slice":
                print(f"clock {d['cond']:18} lp={d['cpu_lp']:2} t={d['t_ms']:5.0f} ms trip {d['median_us']:5.2f} us "
                      f"P{d['pstate']} sm {d['sm_mhz']} mem {d['mem_mhz']} gen{d['pcie_gen']}")
            elif t == "stream2":
                print(f"F1 {d['cond']:22} stream2 ops/s {d['stream2_ops_per_s']:7.0f} mean {d['stream2_op_mean_us']:9.1f} "
                      f"max {d['stream2_op_max_us']:9.1f} us; stream1 ops/s {d['stream1_ops_per_s']:6.0f} sm {d.get('sm_mhz_end')}")
            elif t == "stream2b":
                print(f"F2 {d['setup']:27} {d['op']:11} {d['cond']:22} ops/s {d['stream2_ops_per_s']:7.0f} "
                      f"mean {d['stream2_op_mean_us']:9.1f} max {d['stream2_op_max_us']:9.1f} us sm {d.get('sm_mhz_end')}")
            elif t == "cell_lps":
                print(f"   cpu layer ran on LPs {d['cpu_layer_lp_counts']}")
                print(f"   late starts >1 ms: {d['late_starts_over_1ms']} (dispatcher paused: "
                      f"{d.get('late_starts_dispatcher_paused', '-')}, neither: {d.get('late_starts_neither', '-')}; worker was off the CPU: "
                      f"{d['late_starts_worker_was_off_cpu']}); by late LP {d['late_starts_by_late_lp']}; "
                      f"late LP == cpu-layer LP {d['late_starts_on_cpu_layer_lp']}; ideal LPs {d.get('cpu_layer_thread_ideal_lp_counts')}")
            elif t == "tail_cell":
                if "error" in d:
                    print("tail_cell", d)
                    continue
                print(f"\ncell {d['cell']}: median {d['median_us']:.0f} p90 {d['p90_us']:.0f} "
                      f"p99 {d['p99_us']:.0f} max {d['max_us']:.0f} us; slow {d['slow_tokens']} of "
                      f"{d['tokens']}; data_ok {d['data_ok']}; clock err {d['clock_offset_err_us']} us, "
                      f"drift {d.get('clock_drift_ppm', '-')} ppm; stamps missing {d.get('stamps_missing_tokens', '-')}; "
                      f"nvml every {d.get('nvml_every', 1)} ({d.get('nvml_call_median_us', '-')} us)")
                print(f"   phase medians {d['phase_median_us']}")
                print(f"   phase p99     {d['phase_p99_us']}")
                print(f"   slow tokens by cause {d.get('slow_by_cause')}")
        slow = [d for d in rows if d["test"] == "slow_token"]
        if slow:
            print("\nslow tokens:")
            for d in slow:
                print(f"  {d['cell']:36} k={d['k']:3} t={d['t_ms']:8.1f} ms {d['us']:7.0f} us (+{d['excess_us']:.0f}) "
                      f"worst={d.get('worst_phase')} L{d.get('worst_layer')} {d.get('worst_us', 0):.0f} us "
                      f"(+{d.get('worst_excess_us', 0):.0f}); cpu lp {d.get('layer_cpu_lp')} "
                      f"wk max {d.get('layer_worker_max_us', 0):.0f} med {d.get('layer_worker_median_us', 0):.0f} "
                      f"skew {d.get('layer_worker_start_skew_us', 0):.0f} late lp {d.get('layer_late_worker_lp')} "
                      f"late gap {d.get('layer_late_worker_gap_before_us', 0):.0f} disp gap {d.get('layer_dispatcher_wait_gap_us', 0):.0f} "
                      f"main gap {d.get('layer_main_gpu_wait_gap_us', 0):.1f} main off {d.get('layer_main_wait_off_cpu_us', 0):.0f} "
                      f"cpu-thread off {d.get('layer_cpu_thread_off_cpu_us', 0):.0f} wk off {d.get('layer_worker_off_cpu_max_us', 0):.0f}"
                      f"@{d.get('layer_worker_off_cpu_lp')} post {d.get('layer_dispatcher_post_us', 0):.0f} "
                      f"store {d.get('layer_release_store_lag_us', 0):.0f} share {d.get('worst_layer_share', 0):.2f} nvml-before {d.get('after_nvml')} "
                      f"sm {d['sm_mhz']} -> {d.get('cause')}")


if __name__ == "__main__":
    main(sys.argv[1:])
