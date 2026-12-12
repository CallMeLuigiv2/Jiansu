# E15c-hags: the same runs with HAGS off (results/E15c-diag) and on (results/E15c-hags), side by side.
# usage: python tools/hags_compare.py > results/E15c-hags/out-compare.txt
import json, subprocess, sys

def tables(d):
    return subprocess.run([sys.executable, "tools/e15c_diag_tables.py", d], capture_output=True, text=True, check=True).stdout

def section(text, head):
    out, on = {}, False
    for l in text.splitlines():
        if l.startswith("## "): on = l.startswith(head)
        elif on and l.startswith("| ") and not l.startswith("| cell"):
            c = [x.strip() for x in l.split("|")[1:-1]]
            out[c[0]] = (int(c[1]), int(c[2]), int(c[3]), int(c[5]))
    return out

off, on = tables("results/E15c-diag"), tables("results/E15c-hags")
for head in ("## B, quiet PC", "## B, background CPU load"):
    a, b = section(off, head), section(on, head)
    print(head[3:])
    print("| cell | HAGS off: median / p90 / p99 us, slow | HAGS on: median / p90 / p99 us, slow |")
    print("|---|---|---|")
    for k in a:
        if k in b:
            x, y = a[k], b[k]
            print(f"| {k} | {x[0]:,} / {x[1]:,} / {x[2]:,}, {x[3]} | {y[0]:,} / {y[1]:,} / {y[2]:,}, {y[3]} |")
    print()

print("host_func: the callback thread's ideal LP as Windows assigned it, per run (LP: layers)")
for d in ("results/E15c-diag", "results/E15c-hags"):
    for f in ("final-b-quiet", "final-b-noise", "final-b-nvml1"):
        ideals = set()
        for l in open(f"{d}/{f}.jsonl"):
            r = json.loads(l)
            if r.get("test") == "cell_lps" and r["cell"].endswith("host_func"):
                ideals.add(json.dumps(r["cpu_layer_thread_ideal_lp_counts"]))
        print(f"  {d.split('/')[-1]:10} {f:15} {sorted(ideals)}")
print()

print("callback ideal LP set by the probe: host_func, 400 tokens per cell")
print("| cell | HAGS off: median us, slow | HAGS on: median us, slow |")
print("|---|---|---|")
for f in ("final-b-callback_ideal_3", "final-b-callback_ideal_14", "final-b-callback_ideal_15",
          "final-b-high_priority_callback_ideal_14", "final-b-high_priority_callback_ideal_15"):
    res = {}
    for d in ("results/E15c-diag", "results/E15c-hags"):
        for l in open(f"{d}/{f}.jsonl"):
            r = json.loads(l)
            if r["test"] == "tail_cell": res.setdefault(r["cell"], {})[d] = (round(r["median_us"]), r["slow_tokens"], r["tokens"])
    for cell, v in res.items():
        a, b = v["results/E15c-diag"], v["results/E15c-hags"]
        print(f"| {cell} | {a[0]:,}, {a[1]} of {a[2]} | {b[0]:,}, {b[1]} of {b[2]} |")
print()

print("who_wakes with HAGS on: the two System threads that run per piece of work, three runs (final-k, -rep2, -rep3)")
print("| kind | run | ops/s | thread 1584 (priority 8): per op, per submission | thread 1592 (priority 16): per op, per submission |")
print("|---|---|---|---|---|")
for f in ("final-k", "final-k-rep2", "final-k-rep3"):
    for l in open(f"results/E15c-hags/{f}.jsonl"):
        r = json.loads(l)
        if "kind" not in r: continue
        th = {t["thread_id"]: t for t in r["top_threads"] if t["process"] == "System"}
        g = lambda tid: "-" if tid not in th else f'{th[tid]["cs_per_op"]}, {th[tid]["cs_per_submission"]}'
        print(f'| {r["kind"]} | {f} | {r["ops_per_s"]:,} | {g(1584)} | {g(1592)} |')
print()

print("concur_check (final-i): verdicts")
for d in ("results/E15c-diag", "results/E15c-hags"):
    v, eng = {}, None
    for l in open(f"{d}/final-i.jsonl"):
        r = json.loads(l)
        if r["test"] == "setup": eng = r.get("async_engine_count")
        if r["test"] == "concur": v[r["verdict"]] = v.get(r["verdict"], 0) + 1
    print(f"  {d.split('/')[-1]:10} async_engine_count {eng}  {v}")
