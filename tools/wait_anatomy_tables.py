# wait_anatomy (E15c-hags): medians over the runs given, per part.
# usage: python tools/wait_anatomy_tables.py results/E15c-hags/wait-anatomy-rep*.jsonl
import json, sys, statistics as S, collections
runs = [[json.loads(l) for l in open(f)] for f in sys.argv[1:]]
print(f"runs: {len(runs)}; probe {runs[0][0]['probe']}; HwSchMode {runs[0][0]['hags_hwschmode']}")
print("\nW1: answer time (CPU writes the value -> CPU sees the GPU's flag) against the delay D before the write")
print("| D us | answer median us, the six readings (3 runs x 2 passes), sorted | p10 | p90 | LP 0 interrupts per trip | DPCs per trip |")
print("|---|---|---|---|---|---|")
w1 = collections.defaultdict(list); cold = 0
for rows in runs:
    for d in rows:
        if d["test"] == "w1_delay":
            if d["cold"]: cold += 1; continue
            w1[d["delay_us"]].append(d)
for dl in sorted(w1):
    v = w1[dl]; m = lambda k: S.median(x[k] for x in v)
    print(f"| {dl} | {', '.join(str(round(x['answer_median_us'], 1)) for x in sorted(v, key=lambda x: x['answer_median_us']))} "
          f"| {m('answer_p10_us'):.1f} | {m('answer_p90_us'):.1f} | {m('lp0_interrupts_per_op'):.2f} | {m('lp0_dpcs_per_op'):.2f} |")
print(f"(rows marked cold, left out: {cold})")
print("\nW2: 64 operations queued, none blocks; time per operation (median of runs)")
print("| kind | from the flush | from the first enqueue | LP 0 interrupts per op | DPCs per op |")
print("|---|---|---|---|---|")
w2 = collections.defaultdict(list)
for rows in runs:
    for d in rows:
        if d["test"] == "w2_no_block": w2[d["kind"]].append(d)
for k, v in w2.items():
    m = lambda f: S.median(x[f] for x in v)
    print(f"| {k} | {m('per_op_from_flush_median_us'):.1f} | {m('per_op_from_first_enqueue_median_us'):.1f} | {m('lp0_interrupts_per_op'):.2f} | {m('lp0_dpcs_per_op'):.2f} |")
print("\nW3: trains; when each step shows in host memory, us from the first enqueue call (median of runs);")
print("gap = median time from the step before (k = tiny kernel, w = stream write, s = satisfied wait then write)")
w3 = collections.defaultdict(list)
for rows in runs:
    for d in rows:
        if d["test"] == "w3_train": w3[(d["kind"], d["lp0_busy"])].append(d)
for (k, busy), v in w3.items():
    n = v[0]["steps"]; idx = range(n) if n <= 8 else list(range(0, n, 8)) + [n - 1]
    vis = [S.median(x["visible_from_first_enqueue_us"][i] for x in v) for i in idx]
    gap = [S.median(x["gap_median_us"][i] for x in v) if i else None for i in idx]
    enq = S.median(x["enqueue_median_us"] for x in v)
    print(f"- {k}{' (LP 0 kept busy)' if busy else ''}: enqueue calls {enq:.1f} us in all; "
          f"LP 0 interrupts per op {S.median(x['lp0_interrupts_per_op'] for x in v):.2f}, DPCs per op {S.median(x['lp0_dpcs_per_op'] for x in v):.2f}")
    print(f"    steps {'all' if n <= 8 else 'every 8th and the last'}: shows at {[round(x, 1) for x in vis]}")
    print(f"    gaps: {[None if g is None else round(g, 1) for g in gap]}")
    per = [g for x in v for g in x["gap_median_us"][2:] if g is not None]  # each run, from the third step on
    print(f"    each run, gaps from the third step on: {min(per):.1f} to {max(per):.1f}; "
          f"LP 0 interrupts per op {min(x['lp0_interrupts_per_op'] for x in v):.2f} to {max(x['lp0_interrupts_per_op'] for x in v):.2f}, "
          f"DPCs per op {min(x['lp0_dpcs_per_op'] for x in v):.2f} to {max(x['lp0_dpcs_per_op'] for x in v):.2f}")
print("\nW2 each run, per op from the flush:")
for k, v in w2.items():
    print(f"  {k}: {min(x['per_op_from_flush_median_us'] for x in v):.1f} to {max(x['per_op_from_flush_median_us'] for x in v):.1f}")
print("\nREF: round trip through a kernel polling host memory, median us per run:",
      [d["median_us"] for rows in runs for d in rows if d["test"] == "ref_poll_kernel"])
