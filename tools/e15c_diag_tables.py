"""The E15c-diag notebook tables, from the final runs (results/E15c-diag/final-*.jsonl).

    python tools/e15c_diag_tables.py [results/E15c-diag]

Every number in the notebook's E15c-diag section is printed here, so the write-up can be
checked against the data. Reads only; prints Markdown-ish tables.
"""

import collections
import glob
import json
import os
import sys


def rows(path):
    out = []
    if not os.path.exists(path):
        print(f"(missing: {path})")
        return out
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            if line.strip():
                try:
                    out.append(json.loads(line))
                except json.JSONDecodeError:
                    print(f"{path}:{n}: not JSON, skipped")
    return out


def lp0c(d, k):
    c = d.get("counters") or {}
    return c[k][0] if c else float("nan")


def main(rdir):
    P = lambda name: os.path.join(rdir, name + ".jsonl")

    print("\n## A: round trips pinned to one LP (2 s each), LP 0's counters")
    print("| window | LP | trips/s | median us | LP0 int/s | LP0 % int | LP0 DPC/s | all-LP int/s | sm MHz |")
    for d in rows(P("final-a")):
        if d["test"] == "lp0":
            print(f"| {d['cond']} | {d['cpu_lp']} | {d['trips_per_s']:.0f} | {d['median_us']:.2f} | "
                  f"{lp0c(d, 'interrupts_per_s'):.0f} | {lp0c(d, 'interrupt_time_pct'):.1f} | "
                  f"{lp0c(d, 'dpcs_queued_per_s'):.0f} | {d['interrupts_per_s_all_lps']:.0f} | {d['sm_mhz_end']} |")

    print("\n## A2: which work raises LP 0's interrupts (thread on LP 4)")
    print("| condition | ops/s | LP0 int/s | LP0 % int | LP0 DPC/s | int per op | sm MHz |")
    for d in rows(P("final-a2")):
        if d["test"] == "a2":
            ops = d["ops_per_s"]
            per = d["lp0_interrupts_per_s"] / ops if ops else float("nan")
            print(f"| {d['cond']} | {ops:.0f} | {d['lp0_interrupts_per_s']:.0f} | {d['lp0_interrupt_time_pct']:.1f} | "
                  f"{d['lp0_dpcs_per_s']:.0f} | {per:.2f} | {d['sm_mhz_end']} |")

    print("\n## C: chains, GPU time per op (events between ops) and per layer")
    print("| chain | op medians us | sum of op medians | per layer, events | per layer, no events | LP0 int/s in loop |")
    for d in rows(P("final-c")):
        if d["test"] == "chain":
            om = d["op_us_median"]
            s = sum(om) if isinstance(om, list) else om
            print(f"| {d['kind']} | {om} | {s:.1f} | {d['per_layer_with_events_us']:.1f} | "
                  f"{d['per_layer_without_events_us']:.1f} | {lp0c(d, 'interrupts_per_s'):.0f} |")

    def tail_table(name, title):
        rs = rows(P(name))
        print(f"\n## {title} ({name})")
        print("| cell | median us | p90 | p99 | max | slow | causes | drift ppm | off err us | nvml every |")
        for d in rs:
            if d["test"] == "tail_cell" and "error" not in d:
                print(f"| {d['cell']} | {d['median_us']:.0f} | {d['p90_us']:.0f} | {d['p99_us']:.0f} | {d['max_us']:.0f} | "
                      f"{d['slow_tokens']} | {d['slow_by_cause']} | {d['clock_drift_ppm']} | {d['clock_offset_err_us']} | "
                      f"{d['nvml_every']} |")
        for d in rs:
            if d["test"] == "noise":
                print(f"   noise {d['variant']}: {d['threads']} threads, {d['wakes_per_s']:.0f} wakes/s, "
                      f"gpu frames/s {d['gpu_frames_per_s']}, mean {d['gpu_frame_mean_us']} us, max {d['gpu_frame_max_us']} us")
        late = collections.Counter()
        for d in rs:
            if d["test"] == "cell_lps":
                late["late>1ms"] += d["late_starts_over_1ms"]
                late["worker_off"] += d["late_starts_worker_was_off_cpu"]
                late["dispatcher"] += d["late_starts_dispatcher_paused"]
                late["neither"] += d["late_starts_neither"]
        print(f"   late worker starts over 1 ms, all cells: {dict(late)}")
        for d in rs:
            if d["test"] == "cell_lps" and "host_func" in d["cell"]:
                print(f"   {d['cell']}: callback LPs {d['cpu_layer_lp_counts']}; late by LP {d['late_starts_by_late_lp']}; "
                      f"late on the callback's LP {d['late_starts_on_cpu_layer_lp']}; ideal {d['cpu_layer_thread_ideal_lp_counts']}; priority {d.get('cpu_layer_thread_priority_counts')}")
        phase_rows = [d for d in rs if d["test"] == "tail_cell" and "error" not in d]
        if phase_rows:
            print("   phase medians per layer (us): cell: start / down / gpu_down / signal / cpu / up / gpu / up_gpu / end")
            print("   (zero copy has gpu_down, signal, up, gpu; copy engines have down and up_gpu instead)")
            for d in phase_rows:
                pm = d["phase_median_us"]
                print(f"   {d['cell']}: {pm['start']} / {pm['down']} / {pm['gpu_down']} / {pm['signal']} / {pm['cpu']} / "
                      f"{pm['up']} / {pm['gpu']} / {pm['up_gpu']} / {pm['end']}  (signal+up {pm['signal'] + pm['up']:.1f})")
        sl = [d for d in rs if d["test"] == "slow_token"]
        toks = [d for d in rs if d["test"] == "tok"]
        if toks and "after_nvml" in toks[0]:
            after = sum(1 for d in toks if d["after_nvml"])
            print(f"   tokens right after an NVML read: {after} of {len(toks)}; slow ones among them: "
                  f"{sum(1 for d in sl if d.get('after_nvml'))} of {len(sl)} slow")
        if sl:
            unexpl = [d for d in sl if d.get("cause") in ("unexplained", "cpu_layer_slow_while_running", "spread_over_layers")]
            print(f"   slow tokens: {len(sl)}; of them unexplained / still-running / spread: {len(unexpl)}")
            for d in unexpl[:8]:
                print(f"     {d['cell']} k={d['k']} {d['us']:.0f} us worst {d.get('worst_phase')} L{d.get('worst_layer')} "
                      f"+{d.get('worst_excess_us', 0):.0f} share {d.get('worst_layer_share')} phase cause {d.get('worst_phase_cause')} "
                      f"late gap {d.get('layer_late_worker_gap_before_us')} skew {d.get('layer_worker_start_skew_us')} "
                      f"post {d.get('layer_dispatcher_post_us')} cpu-off {d.get('layer_cpu_thread_off_cpu_us')}")

    tail_table("final-b-quiet", "B, quiet PC, 500 tokens per cell")
    tail_table("final-b-noise", "B, background CPU load, 400 tokens per cell")
    for n in ("1", "25", "0"):
        tail_table(f"final-b-nvml{n}", f"B, NVML read after every {n}th token (0: never), base + 12 heavy, twice")

    print("\n## G: a second context drawing a frame every 16.7 ms while our context does ...")
    print("| our side | reads per frame | frames/s | frame mean us | frame max us | our slow tokens | our median us |")
    for f in sorted(glob.glob(os.path.join(rdir, "final-g-*.jsonl"))):
        rs = rows(f)
        name = os.path.basename(f)[len("final-g-"):-len(".jsonl")]
        side, gn = name.rsplit("-", 1)
        nz = [d for d in rs if d["test"] == "noise"]
        tc = [d for d in rs if d["test"] == "tail_cell" and "error" not in d]
        for d in nz:
            print(f"| {side} | {gn} | {d['gpu_frames_per_s']} | {d['gpu_frame_mean_us']} | {d['gpu_frame_max_us']} | "
                  f"{tc[0]['slow_tokens'] if tc else '-'} | {tc[0]['median_us'] if tc else '-'} |")

    print("\n## E: round trips in 100 ms slices, by GPU state (final-e)")
    by = collections.defaultdict(list)
    for d in rows(P("final-e")):
        if d["test"] == "clock_slice":
            by[(d["cond"], d["cpu_lp"], d["pstate"], d["mem_mhz"], d["pcie_gen"])].append((d["median_us"], d["sm_mhz"], d["t_ms"]))
    for k, v in by.items():
        meds = [x[0] for x in v]
        sms = sorted(set(x[1] for x in v))
        print(f"   {k[0]} LP{k[1]} P{k[2]} mem {k[3]} gen{k[4]}: {len(v)} slices, trip {min(meds):.2f}-{max(meds):.2f} us, "
              f"sm {sms[0]}-{sms[-1]}, t {min(x[2] for x in v):.0f}-{max(x[2] for x in v):.0f} ms")

    print("\n## F: a second stream's op while stream 1 ... (final-f)")
    for d in rows(P("final-f")):
        if d["test"] == "stream2":
            print(f"   F1 {d['cond']:22} mean {d['stream2_op_mean_us']:>10.1f} max {d['stream2_op_max_us']:>10.1f} us, "
                  f"{d['stream2_ops_per_s']:.0f}/s, sm {d['sm_mhz_end']}")
        elif d["test"] == "stream2b":
            print(f"   F2 {d['setup']:27} {d['op']:11} {d['cond']:22} mean {d['stream2_op_mean_us']:>10.1f} "
                  f"max {d['stream2_op_max_us']:>10.1f} us, {d['stream2_ops_per_s']:.0f}/s, sm {d['sm_mhz_end']}")

    print("\n## H: LP 0 with and without the queue (final-h)")
    for d in rows(P("final-h")):
        if d["test"] in ("lp0_poll",):
            print(f"   {d['mode']:26} LP{d['cpu_lp']:2} trip {d['median_us']:5.2f} us, {d['trips_per_s']:.0f}/s, "
                  f"LP0 int/s {d['lp0_interrupts_per_s']:.0f} ({d['lp0_interrupt_time_pct']}%), dpc/s {d['lp0_dpcs_per_s']:.0f}, "
                  f"sm {d['sm_mhz']} mem {d['mem_mhz']} gen{d['pcie_gen']}")
        elif d["test"] == "other_work":
            print("   " + json.dumps(d))

    print("\n## H-idle: LP 0 and LP 2 from an idle and a warm GPU, 200 ms slices (final-h-idle)")
    by = collections.defaultdict(list)
    for d in rows(P("final-h-idle")):
        if d["test"] == "idle_trace":
            by[(d["start"], d["cpu_lp"], d["pstate"], d["sm_mhz"] // 100 * 100)].append(d)
    for k, v in by.items():
        m = [x["median_us"] for x in v]
        ipt = [x["interrupts_per_trip"] for x in v]
        print(f"   {k[0]:9} LP{k[1]} P{k[2]} sm~{k[3]}: {len(v)} slices, trip {min(m):.2f}-{max(m):.2f} us, "
              f"LP0 interrupts per trip {min(ipt):.2f}-{max(ipt):.2f}")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "results/E15c-diag")
