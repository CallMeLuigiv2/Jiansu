#!/usr/bin/env python3
"""Summarise the E15d stall loops (results/E15d-stall): python tools/stall_tables.py

loop1/: summary.jsonl (a line per cell and per pass), pass-23.* (the failed pass), powershell-starts.txt
loop2/: passes.jsonl.gz (every record except per-token ones, with its pass number), pass-162.* (the
        failed pass, with the gpu_wait_gave_up record), powershell-starts.txt, blocked-process.txt, probe-sha.txt
"""
import collections
import datetime as dt
import gzip
import json
import math
import os

R = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "results", "E15d-stall")
BIG_US = 20000  # "long" token: over 20 ms (a token's median is about 7 to 10 ms)


def sec(hms):
    h, m, s = hms.split(":")
    return int(h) * 3600 + int(m) * 60 + float(s)


def starts(loop):
    return [sec(x.strip()) for x in open(os.path.join(R, loop, "powershell-starts.txt")) if x.strip() and not x.startswith("#")]


def since_last(t, ss):
    prev = [x for x in ss if x <= t]
    return t - prev[-1] if prev else None


def poisson_tail(k, lam):  # P(X >= k)
    return 1 - sum(math.exp(-lam) * lam**i / math.factorial(i) for i in range(k))


def short(cell):
    return cell.split("/")[-1]


def main():
    # ---- loop 1
    s1 = [json.loads(x) for x in open(os.path.join(R, "loop1", "summary.jsonl"))]
    p1 = [r for r in s1 if "cells" in r]
    c1 = [r for r in s1 if "cell" in r]
    print("== loop 1 (summaries only)")
    print(f"passes {len(p1)}, failed {sum(1 for r in p1 if r['error'] or r['exit_code'] != 0)}, cells {len(c1)}, "
          f"tokens {sum(r['tokens'] for r in c1)}")
    for r in p1:
        if r["error"]:
            print(f"  pass {r['pass']} (started {r['start']}): {r['error']}")
    print(f"  cells whose longest token is over {BIG_US // 1000} ms: {sum(1 for r in c1 if r['max_us'] > BIG_US)}")
    for r in c1:
        if r["max_us"] > 200000:
            print(f"  pass {r['pass']} (started {r['start']}) {short(r['cell'])}: longest token {r['max_us'] / 1000:.1f} ms")

    # ---- loop 2
    recs = [json.loads(x) for x in gzip.open(os.path.join(R, "loop2", "passes.jsonl.gz"), "rt")]
    cells = [r for r in recs if r["test"] == "tail_cell"]
    done = [r for r in recs if r["test"] == "done"]
    slow = [r for r in recs if r["test"] == "slow_token"]
    print("\n== loop 2 (probe", open(os.path.join(R, "loop2", "probe-sha.txt")).read().strip(), ")")
    print(f"passes {len(done)}, failed {sum(1 for r in done if r.get('error'))}, cells {len(cells)}, "
          f"tokens {sum(r['tokens'] for r in cells)}")
    print(f"slow tokens (over 1.5 x the cell's median): {len(slow)}; by cause {collections.Counter(r['cause'] for r in slow).most_common()}")
    drift = sorted(r["clock_drift_ppm"] for r in cells if r["cell"].endswith("fused_mailbox_graph+side"))
    print(f"clock drift in the {len(drift)} fused_mailbox_graph+side cells: {drift[0]} to {drift[-1]} ppm")
    gave = [json.loads(x) for x in open(os.path.join(R, "loop2", "pass-162.jsonl")) if '"gpu_wait_gave_up"' in x][0]
    lw = gave["layers"][gave["layer"] - 1]
    print(f"the failure: {gave['local_time']} {short(gave['cell'])} token {gave['k']}: the GPU's wait for layer index "
          f"{gave['layer'] - 1} gave up after {gave['limit_ms']:.0f} ms")
    print(f"  that layer: GPU signalled at {lw['gpu_signalled']} us, CPU saw it at {lw['cpu_saw_signal']}, CPU released at "
          f"{lw['cpu_released']}; slowest worker {lw['worker_max']} us, off the CPU {lw['worker_off_cpu_max']} us on LP "
          f"{lw['worker_off_cpu_lp']}; the layer's thread off the CPU {lw['cpu_thread_off_cpu']} us; "
          + (f"the next layer's GPU work done at {gave['layers'][gave['layer']]['gpu_work_done']} us"
             if gave["layer"] < len(gave["layers"]) else "(the last layer)"))

    # long tokens, with the failure as one more
    ss = starts("loop2")
    big = [r for r in slow if r["us"] > BIG_US]
    ev = [{"t": r["local_time"], "ms": r["us"] / 1000, "cell": short(r["cell"]), "cause": r["cause"],
           "lp": r["layer_worker_off_cpu_lp"] if r["cause"] == "worker_off_cpu_during_its_job" else
                 r["layer_late_worker_lp"] if r["cause"] == "worker_off_cpu_before_its_job" else r["layer_cpu_lp"],
           "off_ms": (r["layer_worker_off_cpu_max_us"] if r["cause"] == "worker_off_cpu_during_its_job" else
                      r["layer_late_worker_gap_before_us"] if r["cause"] == "worker_off_cpu_before_its_job" else
                      max(r["layer_cpu_thread_off_cpu_us"], r["layer_main_wait_off_cpu_us"])) / 1000}
          for r in big]
    ev.append({"t": gave["local_time"], "ms": gave["token_us"] / 1000, "cell": short(gave["cell"]) + " (failed)",
               "cause": "worker_off_cpu_during_its_job", "lp": lw["worker_off_cpu_lp"], "off_ms": lw["worker_off_cpu_max"] / 1000})
    ev.sort(key=lambda e: e["t"])
    print(f"\ntokens over {BIG_US // 1000} ms: {len(ev)} (the failed one included); local time, ms, cell, cause, LP "
          f"(the late or off-CPU worker's; else the layer thread's), that thread's off-CPU ms (late start: its gap before "
          f"the start), seconds since the last poller start")
    for e in ev:
        e["dp"] = since_last(sec(e["t"]), ss)
        print(f"  {e['t']} {e['ms']:7.1f}  {e['cell']:34s} {e['cause']:36s} LP {e['lp']:2d} off {e['off_ms']:7.1f}  +{e['dp']:4.1f} s")
    mid8 = sorted(e["off_ms"] for e in ev if e["lp"] == 8 and e["cause"] == "worker_off_cpu_during_its_job")
    print(f"  LP 8, off the CPU during its job, in long tokens: {len(mid8)}: {[round(x, 1) for x in mid8]} ms")
    late8 = sorted(e["off_ms"] for e in ev if e["lp"] == 8 and e["cause"] == "worker_off_cpu_before_its_job")
    print(f"  LP 8, late start (its gap before the start), in long tokens: {len(late8)}: {[round(x, 1) for x in late8]} ms")
    by = collections.Counter((e["cause"], e["lp"]) for e in ev)
    print("  by cause and LP:", sorted(by.items(), key=lambda kv: (kv[0][0], kv[0][1])))

    # LPs over all cells: worker starts over 1 ms late
    late = collections.Counter()
    n_late = 0
    for r in recs:
        if r["test"] == "cell_lps":
            n_late += r["late_starts_over_1ms"]
            for k, v in r["late_starts_by_late_lp"].items():
                late[int(k)] += v
    print(f"\nworker starts over 1 ms late, all cells: {n_late}; by the late worker's LP {sorted(late.items())}")
    sl = collections.Counter()
    for r in slow:
        if r["cause"] == "worker_off_cpu_before_its_job":
            sl[("before", r["layer_late_worker_lp"])] += 1
        if r["cause"] == "worker_off_cpu_during_its_job":
            sl[("during", r["layer_worker_off_cpu_lp"])] += 1
    for kind in ("before", "during"):
        d = {lp: n for (k, lp), n in sl.items() if k == kind}
        print(f"slow tokens, worker off the CPU {kind} its job, by LP: {sorted(d.items())} (LP 8: {d.get(8, 0)} of {sum(d.values())})")

    # the poller: its PowerShell console starts every 30 s; a query window of about 5 s from each
    gaps = collections.Counter(round(b - a) for a, b in zip(ss, ss[1:]))
    print(f"\npoller console starts in loop 2: {len(ss)}, intervals (s): {gaps.most_common(3)}")
    for w in (1, 5):
        n_in = sum(1 for e in ev if e["dp"] is not None and e["dp"] < w)
        lam = len(ev) * w / 30
        print(f"  long tokens starting within {w} s after a start: {n_in} of {len(ev)}; uniform over 30 s would give "
              f"{lam:.1f} (P(>= {n_in}) = {poisson_tail(n_in, lam):.3g}, tokens counted one by one)")
    # episodes: long tokens less than 2 s apart count once (the first token's time)
    epi = []
    for e in ev:
        if not epi or sec(e["t"]) - sec(epi[-1][-1]["t"]) >= 2:
            epi.append([e])
        else:
            epi[-1].append(e)
    n_ep = sum(1 for g in epi if g[0]["dp"] is not None and g[0]["dp"] < 1)
    print(f"  as episodes (tokens under 2 s apart counted once): {len(epi)} episodes, {n_ep} within 1 s after a start; "
          f"uniform would give {len(epi) / 30:.1f} (P(>= {n_ep}) = {poisson_tail(n_ep, len(epi) / 30):.3g})")
    hist = collections.Counter(int(e["dp"] // 5) * 5 for e in ev if e["dp"] is not None)
    print("  seconds since the last start, 5 s bins:", sorted(hist.items()))

    # whole minutes: something on the PC runs at hh:mm:00 (a program's per-minute process start is blocked at about :01.2)
    blk = [sec(x.strip()) for x in open(os.path.join(R, "loop2", "blocked-process.txt")) if x.strip() and not x.startswith("#")]
    mode = collections.Counter(round(x % 60, 1) for x in blk).most_common(1)[0][0]
    at = [x for x in blk if abs(x % 60 - mode) < 0.2]
    print(f"\nblocked-process events in loop 2: {len(blk)}; {len(at)} of them {mode} s (+-0.2) after a whole minute, in "
          f"{len({int(x // 60) for x in at})} distinct minutes of {round((ss[-1] - ss[0]) / 60)}")
    at_min = [e for e in ev if (sec(e["t"]) % 60) < 0.010]
    lam = len(ev) * 0.010 / 60
    print(f"  long tokens starting within 10 ms after a whole minute: {len(at_min)} of {len(ev)} "
          f"({[e['t'] for e in at_min]}); uniform would give {lam:.4f} (P(>= {len(at_min)}) = {poisson_tail(len(at_min), lam):.2g}); "
          f"of them within 5 s after a utility start: {sum(1 for e in at_min if e['dp'] is not None and e['dp'] < 5)}")
    rest = [e for e in ev if not (e["dp"] is not None and e["dp"] < 5) and e not in at_min]
    print(f"  long tokens neither within 5 s after a utility start nor at a whole minute: {len(rest)} of {len(ev)}")

    # the longest token per cell kind, both loops (loop 2's failed token from its record)
    mx = collections.defaultdict(float)
    for r in c1 + cells:
        mx[short(r["cell"])] = max(mx[short(r["cell"])], r["max_us"] / 1000)
    mx[short(gave["cell"])] = max(mx[short(gave["cell"])], gave["token_us"] / 1000)
    print("\nlongest token per cell kind, both loops (ms; loop 1's failed token not recorded):",
          {k: round(v, 1) for k, v in sorted(mx.items())})

    # the stalls of a second or more
    print("\nstalls of a second or more:")
    for r in slow:
        if r["us"] > 500000:
            t0 = sec(r["local_time"])
            # the stalled layer starts about worst_layer x the median layer time into the token
            ends = t0 + r["us"] / 1e6
            nxt = min((x for x in ss if x > t0), default=None)
            if nxt is None:
                continue
            print(f"  loop 2 pass {r['pass']} {short(r['cell'])}: token from {r['local_time']} for {r['us'] / 1000:.1f} ms "
                  f"(phase {r['worst_phase']} of layer {r['worst_layer']}: {r['worst_us'] / 1000:.1f} ms; main thread off the CPU "
                  f"{r['layer_main_wait_off_cpu_us'] / 1000:.1f} ms while waiting); the token ended about "
                  f"{dt.timedelta(seconds=ends)}; the next poller console start {dt.timedelta(seconds=nxt)} "
                  f"({(nxt - ends) * 1000:+.0f} ms from the token's end)")
    # loop 1's: only its cell is known; place the cell from loop 2's slow tokens of the same cell
    off = collections.defaultdict(list)
    sysr = {r["pass"]: r["unix_time"] for r in recs if r["test"] == "system"}
    for r in slow:
        if r["pass"] in sysr:
            st = dt.datetime.fromtimestamp(sysr[r["pass"]])
            off[short(r["cell"])].append(sec(r["local_time"]) - (st.hour * 3600 + st.minute * 60 + st.second))
    s1_starts = starts("loop1")
    for r in c1:
        if r["max_us"] > 200000:
            o = off.get(short(r["cell"]), [])
            if not o:
                print(f"  loop 1 pass {r['pass']} {short(r['cell'])}: {r['max_us'] / 1000:.1f} ms; no loop-2 slow token to place it")
                continue
            p0 = sec(r["start"].split(" ")[1])
            lo, hi = p0 + min(o), p0 + max(o) + 1
            inside = [x for x in s1_starts if lo - 1 <= x <= hi + 1]
            print(f"  loop 1 pass {r['pass']} {short(r['cell'])}: one token of {r['max_us'] / 1000:.1f} ms; in loop 2 this cell's "
                  f"slow tokens came {min(o):.1f} to {max(o):.1f} s after the probe started, so about "
                  f"{dt.timedelta(seconds=round(lo))} to {dt.timedelta(seconds=round(hi))}; poller console starts then: "
                  f"{[str(dt.timedelta(seconds=x)) for x in inside]}")


if __name__ == "__main__":
    main()
