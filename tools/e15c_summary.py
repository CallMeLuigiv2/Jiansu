"""Summarises E15c runs (results/E15c/run-*.jsonl) into the tables of the lab notebook.

A token cell counts as "clean" when its GPU baseline did not move (before and after
within 10%) and the GPU clock was still above 2700 MHz when its tokens ended. Every cell
is listed; the summary tables use clean cells only.

    python tools/e15c_summary.py results/E15c/run-1.jsonl results/E15c/run-2.jsonl ...
"""

import collections
import json
import statistics
import sys


def load(paths):
    rows = []
    for p in paths:
        with open(p, encoding="utf-8") as f:
            for line in f:
                d = json.loads(line)
                d["_file"] = p
                rows.append(d)
    return rows


def main(paths):
    rows = load(paths)
    runs = {d["_file"]: d["run"] for d in rows if d["test"] == "system"}
    bg = collections.defaultdict(dict)
    for d in rows:
        if d["test"] == "background_cpu":
            bg[runs[d["_file"]]][d["when"]] = d["busy_pct"]

    print("## Conditions\n")
    for r in sorted(bg):
        print(f"- run {r}: background CPU {bg[r].get('start', '?'):.1f}% at start, "
              f"{bg[r].get('end', '?'):.1f}% at end")

    print("\n## Round trip per logical processor (median of medians, us)\n")
    rtt = collections.defaultdict(list)
    for d in rows:
        if d["test"] == "rtt" and "median" in d:
            rtt[(d["gpu"], d["cpu_lp"])].append(d["median"])
    for phase in ("from_idle", "warm", "warm_process_no_core0"):
        cells = {lp: v for (ph, lp), v in rtt.items() if ph == phase}
        if not cells:
            continue
        others = [x for lp, v in cells.items() if lp not in (-1, 0) for x in v]
        line = f"- {phase}: "
        if -1 in cells:
            line += f"not pinned {min(cells[-1]):.1f} to {max(cells[-1]):.1f}"
        if 0 in cells:
            line += f"; LP 0 {min(cells[0]):.1f} to {max(cells[0]):.1f}"
        if others:
            line += f"; LPs 1-23 {min(others):.1f} to {max(others):.1f}"
        print(line)
    pp = [d for d in rows if d["test"] == "cpu_pingpong" and "median" in d]
    if pp:
        lp0 = [d["median"] for d in pp if d["cpu_lp"] == 0]
        rest = [d["median"] for d in pp if d["cpu_lp"] != 0]
        print(f"- cpu_pingpong (no GPU): LP 0 {min(lp0):.2f} to {max(lp0):.2f}; "
              f"others {min(rest):.2f} to {max(rest):.2f}")

    tok = [d for d in rows if d["test"] == "token" and "median" in d]
    for d in tok:
        d["_clean"] = d["baseline_stable"] and d["sm_mhz_after"] >= 2700
        d["_tail"] = d["p90"] / d["median"]

    print("\n## Every token cell\n")
    print("| run | placement | setting | transport | mechanism | order | token us | p90/median "
          "| enqueue us | minus work | minus chain | MHz after | clean | data |")
    print("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|")
    for d in sorted(tok, key=lambda d: (d["setting"], d["transport"], d["mechanism"],
                                        runs[d["_file"]], d["placement"])):
        enq = "-" if d["enqueue_us"] is None else f"{d['enqueue_us']:.0f}"
        data = "ok" if d["data_ok"] and d["final_check_ok"] else "FAIL"
        print(f"| {runs[d['_file']]} | {d['placement']} | {d['setting']} | {d['transport']} | "
              f"{d['mechanism']} | {d['order']} | {d['median']:.0f} | {d['_tail']:.2f} | {enq} | "
              f"{d['token_minus_work_us_per_layer']:.1f} | {d['token_minus_chain_us_per_layer']:.1f} | "
              f"{d['sm_mhz_after']} | {'yes' if d['_clean'] else 'no'} | {data} |")

    print("\n## Clean cells only: median token time across cells (range), us\n")
    groups = collections.defaultdict(list)
    for d in tok:
        if d["_clean"]:
            groups[(d["setting"], d["transport"], d["mechanism"])].append(d)
    order = ["driver_sync", "host_func", "host_func_graph", "mailbox", "mailbox_graph"]
    print("| setting | transport | mechanism | clean cells | token us | minus work, us/layer "
          "| minus chain, us/layer | p90/median | enqueue us |")
    print("|---|---|---|---|---|---|---|---|---|")
    for setting in ("signal_only", "layer_like"):
        for tr in ("copy_engine", "zero_copy"):
            for m in order:
                g = groups.get((setting, tr, m), [])
                if not g:
                    print(f"| {setting} | {tr} | {m} | 0 | - | - | - | - | - |")
                    continue
                t = [d["median"] for d in g]
                w = [d["token_minus_work_us_per_layer"] for d in g]
                c = [d["token_minus_chain_us_per_layer"] for d in g]
                tail = [d["_tail"] for d in g]
                e = [d["enqueue_us"] for d in g if d["enqueue_us"] is not None]
                es = f"{statistics.median(e):.0f}" if e else "-"
                print(f"| {setting} | {tr} | {m} | {len(g)} | {statistics.median(t):.0f} "
                      f"({min(t):.0f}-{max(t):.0f}) | {statistics.median(w):.1f} "
                      f"({min(w):.1f} to {max(w):.1f}) | {statistics.median(c):.1f} "
                      f"({min(c):.1f} to {max(c):.1f}) | {min(tail):.2f}-{max(tail):.2f} | {es} |")

    lps = collections.defaultdict(set)
    for d in tok:
        if d["mechanism"].startswith("host_func"):
            lps[d["placement"]].update(d["cpu_layer_lps"])
    for pl, s in sorted(lps.items()):
        print(f"\nhost_func callbacks ran on LPs {sorted(s)} ({pl})")


if __name__ == "__main__":
    main(sys.argv[1:])
