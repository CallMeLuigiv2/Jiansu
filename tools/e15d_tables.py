"""The E15d tables, from results/E15d/*.jsonl. Every number in the notebook's E15d entry is printed here.

    python tools/e15d_tables.py [results/E15d]
"""

import collections
import glob
import json
import os
import statistics as S
import sys


def rows(path):
    if not os.path.exists(path):
        print(f"(missing: {path})")
        return []
    with open(path, encoding="utf-8") as f:
        return [json.loads(l) for l in f if l.strip()]


def tail_table(path, title):
    print(f"\n## {title} ({os.path.basename(path)})")
    print("| cell | median us | p90 | p99 | max | slow | causes | signal | up | signal+up | cpu | gpu | gpu_down "
          "| clock err us (poll) | clock err us (stream) | poll - stream us | data ok |")
    print("|" + "---|" * 17)
    extra = {d["cell"]: d for d in rows(path) if d.get("test") == "cell_e15d"}
    for d in rows(path):
        if d.get("test") != "tail_cell":
            continue
        if "error" in d:
            print(f"| {d['cell']} | error: {d['error']} |")
            continue
        pm = d["phase_median_us"]
        print(f"| {d['cell']} | {d['median_us']:.0f} | {d['p90_us']:.0f} | {d['p99_us']:.0f} | {d['max_us']:.0f} "
              f"| {d['slow_tokens']} | {d['slow_by_cause']} | {pm['signal']:.1f} | {pm['up']:.1f} "
              f"| {pm['signal'] + pm['up']:.1f} | {pm['cpu']:.1f} | {pm['gpu']:.1f} | {pm['gpu_down']:.1f} "
              f"| {d['clock_offset_err_poll_us']:.2f} | {d['clock_offset_err_stream_us']:.2f} "
              f"| {d['clock_offset_poll_minus_stream_us']:+.2f} | {d['data_ok']} |")
    print("\nCopy-in after a kernel wait (in the gpu phase) and dss's calls before its wait (in its signal phase):")
    for cell, e in extra.items():
        if e["copy_in_after_wait_median_us"] is not None:
            print(f"  {cell}: copy-in median {e['copy_in_after_wait_median_us']} us, p99 {e['copy_in_after_wait_p99_us']}; "
                  f"raw ns (value, count) {e.get('copy_in_ns_most_common', 'not recorded')}")
        if e["side_calls_before_wait_median_us"] is not None:
            print(f"  {cell}: calls before the wait median {e['side_calls_before_wait_median_us']} us, "
                  f"p99 {e['side_calls_before_wait_p99_us']}")


def main(rdir):
    P = lambda n: os.path.join(rdir, n + ".jsonl")
    for name, title in (("b-quiet", "B, quiet PC, 500 tokens per cell"),
                        ("b-quiet-rep2", "B, quiet PC again, 500 tokens per cell"),
                        ("b-noise", "B, background CPU load, 400 tokens per cell")):
        if os.path.exists(P(name)):
            tail_table(P(name), title)

    gfiles = sorted(f for f in glob.glob(os.path.join(rdir, "g-*-*.jsonl")) if f[-7:-6].isdigit() or f[-8:-6].isdigit())
    if gfiles:
        print("\n## G: a second context drawing a frame every 16.7 ms while our context does ...")
        print("| our side | reads per frame | frames/s | frame mean us | frame max us | our slow tokens | our median us |")
        print("|---|---|---|---|---|---|---|")
        for f in gfiles:
            side, gn = os.path.basename(f)[2:-6].rsplit("-", 1)
            rs = rows(f)
            tok = [d for d in rs if d.get("test") == "tail_cell" and "error" not in d]
            for d in (d for d in rs if d.get("test") == "noise"):
                print(f"| {side} | {gn} | {d['gpu_frames_per_s']} | {d['gpu_frame_mean_us']} | {d['gpu_frame_max_us']} "
                      f"| {tok[0]['slow_tokens'] if tok else '-'} | {tok[0]['median_us'] if tok else '-'} |")

    wa = [rows(f) for f in sorted(glob.glob(os.path.join(rdir, "wait-anatomy-rep*.jsonl")))]
    if wa:
        print(f"\n## wait_anatomy, {len(wa)} runs ({wa[0][0].get('probe')})")
        w1b = collections.defaultdict(list)
        for r in wa:
            for d in r:
                if d["test"] == "w1b" and not d["cold"]:
                    w1b[(d["after_wait"], d["delay_us"])].append(d)
        print("W1b: a blocked wait, then a write or a tiny kernel; answer median us, each reading (runs x passes), sorted")
        for k in sorted(w1b):
            v = w1b[k]
            print(f"  after {k[0]:6} D {k[1]:3}: {sorted(round(x['answer_median_us'], 1) for x in v)}; LP 0 interrupts per trip "
                  f"{min(x['lp0_interrupts_per_op'] for x in v):.2f} to {max(x['lp0_interrupts_per_op'] for x in v):.2f}")
        print("W3 trains: each run's median gap per step (from the second step), range over runs; enqueue (or graph launch) call")
        w3 = collections.defaultdict(list)
        for r in wa:
            for d in r:
                if d["test"] == "w3_train":
                    w3[(d["kind"], d["lp0_busy"], d.get("graph", False))].append(d)
        for (k, busy, g), v in w3.items():
            steps = v[0]["steps"]
            if k == "kernel_write":
                wr = [x["gap_median_us"][i] for x in v for i in range(1, steps) if i % 2 == 1]
                kr = [x["gap_median_us"][i] for x in v for i in range(1, steps) if i % 2 == 0]
                gap = f"write after kernel {min(wr):.1f} to {max(wr):.1f}; kernel after write {min(kr):.1f} to {max(kr):.1f}"
            else:
                gg = [x["gap_median_us"][i] for x in v for i in range(1, steps)]
                g3 = [x["gap_median_us"][i] for x in v for i in range(2, steps)]
                gap = f"all {min(gg):.1f} to {max(gg):.1f}; from the third step {min(g3):.1f} to {max(g3):.1f}"
            enq = [x["enqueue_median_us"] for x in v]
            print(f"  {k:13} {'graph ' if g else 'stream'} {'LP0 busy' if busy else '        '} {gap}; "
                  f"call(s) {min(enq):.1f} to {max(enq):.1f} us; LP 0 int/op {min(x['lp0_interrupts_per_op'] for x in v):.2f} "
                  f"to {max(x['lp0_interrupts_per_op'] for x in v):.2f}")
        ref = [d["median_us"] for r in wa for d in r if d["test"] == "ref_poll_kernel"]
        print(f"REF polling kernel round trip, median per run: {ref}")

    c = rows(P("concur"))
    if c:
        print("\n## concur_check (version " + str(c[0].get("probe")) + ")")
        v = collections.Counter((d["stream2"], d["case"], d["verdict"]) for d in c if d["test"] == "concur")
        for k, n in sorted(v.items()):
            print(f"  {k[0]:28} {k[1]:22} {k[2]:36} {n}")
        cc = collections.defaultdict(list)
        for d in c:
            if d["test"] == "concur_copy":
                cc[(d["stream2"], d["case"])].append(d)
        for k, vv in cc.items():
            print(f"  copy {k[0]:28} {k[1]:26} verdicts {collections.Counter(x['verdict'] for x in vv)}; copy seen "
                  f"{min(x['copy_seen_ms_after_first_enqueue'] for x in vv):.3f} to {max(x['copy_seen_ms_after_first_enqueue'] for x in vv):.3f} ms "
                  f"after its first enqueue; stream 1's flag {min(x['stream1_flag_seen_ms_after_first_enqueue'] for x in vv):.1f} to "
                  f"{max(x['stream1_flag_seen_ms_after_first_enqueue'] for x in vv):.1f} ms")


def sec(t):  # "HH:MM:SS.mmm" -> seconds since midnight
    h, m, x = t.split(":")
    return int(h) * 3600 + int(m) * 60 + float(x)


def freezes_of(gap_rows, min_lps=9):
    """Moments when at least min_lps of the watched LPs stopped together (same 10 ms)."""
    by = collections.defaultdict(list)
    for d in gap_rows:
        by[round(sec(d["local"]), 2)].append(d)
    return {t: v for t, v in sorted(by.items()) if len(v) >= min_lps}


def extra(rdir):
    P = lambda n: os.path.join(rdir, n + ".jsonl")
    if os.path.exists(P("g-slice")):
        print("\n## Time slice: kg beside another context's frames of 2 to 32 reads (g-slice, 1000 tokens each)")
        rs = rows(P("g-slice"))
        cells = [d for d in rs if d["test"] == "tail_cell"]
        ex = [d for d in rs if d["test"] == "cell_e15d"]
        nz = [d for d in rs if d["test"] == "noise"]
        for c, e, n in zip(cells, ex, nz):
            print(f"  {c['cell'].split('/')[0]}: frame mean {n['gpu_frame_mean_us']} us, max {n['gpu_frame_max_us']}; "
                  f"our median {c['median_us']:.0f} us; copy-in pauses over 20 us: "
                  f"{[round(v / 1000) for v in e['copy_in_over_20us_ns']]}")
    for name in ("gap-watch-noise12", "gap-watch-quiet", "gap-watch-tpm"):
        if not os.path.exists(P(name)):
            continue
        rs = rows(P(name))
        st = rs[0]
        g = [d for d in rs if d["test"] == "gap"]
        fz = freezes_of(g)
        print(f"\n## {name}: {st['seconds']} s from {st['local']}, {st['noise_threads']} noise threads, {st['lps']} LPs")
        for d in rs:
            if d["test"] == "lp":
                print(f"  LP {d['lp']:2}: gaps over 0.2 ms {d['gaps_over_0.2ms']}, over 1 ms {d['over_1ms']}, "
                      f"over 10 ms {d['over_10ms']}, longest {d['longest_ms']} ms")
        print(f"  all-LP freezes (9+ LPs in the same 10 ms): {len(fz)}; lengths "
              f"{min(max(x['ms'] for x in v) for v in fz.values()) if fz else '-'} to "
              f"{max(max(x['ms'] for x in v) for v in fz.values()) if fz else '-'} ms; at "
              f"{[v[0]['local'] for v in fz.values()]}")
    if os.path.exists(P("tpm-poke")) and os.path.exists(P("gap-watch-tpm")):
        tp = [d for d in rows(P("tpm-poke")) if d["test"] == "get_random"]
        fz = freezes_of([d for d in rows(P("gap-watch-tpm")) if d["test"] == "gap"])
        near = lambda d: [t for t in fz if -0.05 <= t - sec(d["local"]) <= 0.10]
        slow = [d for d in tp if d["call_us"] > 10000]
        fast = [d for d in tp if d["call_us"] <= 10000]
        print(f"\n## TPM requests (tpm-poke) against the freezes: {len(tp)} requests, all answered: "
              f"{all(d['tbs'] == 0 and d['tpm_rc'] == 0 for d in tp)}")
        for lab, v in (("slow (over 10 ms)", slow), ("fast", fast)):
            if v:
                print(f"  {lab}: {len(v)}, call {min(d['call_us'] for d in v):.0f} to {max(d['call_us'] for d in v):.0f} us; "
                      f"with an all-LP freeze from 50 ms before to 100 ms after the start: {sum(bool(near(d)) for d in v)}")
        lags = [round((near(d)[0] - sec(d["local"])) * 1000) for d in tp if near(d)]
        print(f"  freeze start minus request start: {min(lags)} to {max(lags)} ms")
        used = {t for d in tp for t in near(d)}
        print(f"  freezes with no request near: {[fz[t][0]['local'] for t in fz if t not in used]}")
    for name in ("b-noise",):
        for d in rows(P(name)):
            if d["test"] == "done" and "error" in d:
                print(f"\n## {name} ended early: {d['error']}")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "results/E15d")
    extra(sys.argv[1] if len(sys.argv) > 1 else "results/E15d")
