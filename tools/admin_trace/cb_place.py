# Interrupt and DPC timestamps are handler END times; CSwitch IdealProc is the OLD thread's (see fmt_tests.py).
# Where Windows runs the host_func callback thread, per wake-up, inside one probe's window.
# usage: cb_place.py dump.txt CALLBACK_TID OUR_PID T0_s T1_s
# Threads are reduced to classes, so no third-party program name is printed:
#   idle; our worker (a thread of our process with >= 95 % of >= 100 switch-ins on one even LP 4..22);
#   our other thread (main thread, CUDA driver threads, background-load threads); System; other process.
import sys, collections, statistics as S
f, CB, PID, a, b = sys.argv[1], sys.argv[2], sys.argv[3], float(sys.argv[4]) * 1e6, float(sys.argv[5]) * 1e6
def pid_of(name): return name.split("(")[-1].rstrip(")").strip() if "(" in name else ""
lines = []
for line in open(f, encoding="utf-8", errors="replace"):
    p = [x.strip() for x in line.split(",")]
    if len(p) < 10 or not p[1].isdigit(): continue
    if p[0] in ("CSwitch", "ReadyThread") and a <= int(p[1]) < b: lines.append(p)
# pass 1: our threads and the LPs they ran on
runs = collections.defaultdict(collections.Counter)
for p in lines:
    if p[0] == "CSwitch" and pid_of(p[2]) == PID: runs[p[3]][int(p[16])] += 1
# a worker is pinned: it runs a few times wherever it starts, then only on its LP
workers = {t: c.most_common(1)[0][0] for t, c in runs.items()
           if t != CB and sum(c.values()) >= 100 and c.most_common(1)[0][0] in range(4, 23, 2)
           and c.most_common(1)[0][1] >= 0.95 * sum(c.values())}
def cls(name, tid):
    if name.startswith("Idle"): return "idle"
    if pid_of(name) == PID: return "callback" if tid == CB else ("our worker" if tid in workers else "our other thread")
    return "System" if name.startswith("System") else "other process"
print(f"window {a/1e6:.2f}-{b/1e6:.2f} s; our process: {len(runs)} threads ran; workers (pinned): "
      f"{len(workers)} on LPs {sorted(workers.values())}")
others = sorted(((sum(c.values()), len(c)) for t, c in runs.items() if t not in workers and t != CB), reverse=True)
print(f"  our other threads (switch-ins, LPs used), busiest 14: {others[:14]}")
# pass 2
cur = {}; ideal_seen = collections.Counter(); pending = None
adj = collections.Counter(); cbpri = collections.Counter(); main = collections.Counter(); waits = collections.defaultdict(list)
by_pri = collections.Counter(); disp_at = collections.defaultdict(collections.Counter)
landing = collections.Counter(); busy_rule = collections.Counter(); pre = collections.Counter(); idle_pre = collections.Counter()
ideal = None
for p in lines:
    if p[0] == "CSwitch":
        t, cpu = int(p[1]), int(p[16])
        if p[9] == CB: ideal = int(p[17]); ideal_seen[ideal] += 1
        if p[3] == CB and pending:
            rt, nidle, ist, ipri = pending
            oc = cls(p[8], p[9]); opri = int(p[10])
            kind = "idle LP" if oc == "idle" else ("preempted" if p[12] in ("Running", "Ready", "Standby") else "it had blocked")
            where = "ideal LP" if cpu == ideal else ("ideal's SMT sibling" if ideal is not None and cpu == (ideal ^ 1) else "other LP")
            key = ("no LP idle" if nidle == 0 else "an LP idle", kind, where, oc)
            main[key] += 1; waits[key].append(t - rt); cbpri[(kind, int(p[4]))] += 1; landing[(kind, cpu)] += 1
            if kind == "preempted": pre[(int(p[4]), opri, oc)] += 1
            if kind == "preempted" and nidle > 0: idle_pre[(nidle, where)] += 1
            if nidle == 0: busy_rule[(ist, kind, cpu)] += 1
            if nidle == 0 and kind == "preempted": by_pri[(ipri, cpu)] += 1; disp_at[cpu][(opri, oc)] += 1
            pending = None
        cur[cpu] = (p[2], p[3], int(p[4]))
    elif p[0] == "ReadyThread" and p[5] == CB:
        adj[(p[6], p[7])] += 1
        nidle = sum(1 for v in cur.values() if v[0].startswith("Idle"))
        st = cur.get(ideal)
        ist = "?" if st is None else (f"{cls(st[0], st[1])} pri {st[2]}")
        pending = (int(p[1]), nidle, ist, None if st is None else st[2])
tot = sum(main.values())
w_idle = sum(n for k, n in main.items() if k[0] == "an LP idle"); w_idle_ok = sum(n for k, n in main.items() if k[0] == "an LP idle" and k[1] == "idle LP")
landed_idle = sum(n for k, n in main.items() if k[1] == "idle LP")
n_pre = sum(n for k, n in main.items() if k[1] == "preempted"); n_pre_busy = sum(n for k, n in main.items() if k[1] == "preempted" and k[0] == "no LP idle")
print(f"callback tid {CB}: ideal LP at its switch-outs {dict(ideal_seen)}; wake-ups placed {tot}")
print(f"wake-ups with an LP idle at ready time: {w_idle}, of them ran on an idle LP: {w_idle_ok}; ran on an idle LP in all: {landed_idle} ({100*landed_idle/tot:.1f} %)")
print(f"preemptions: {n_pre}, of them with no LP idle at ready time: {n_pre_busy}")
print(f"ready events (AdjustReason, AdjustIncrement): {adj.most_common(5)}")
print(f"callback priority at switch-in, by kind: {sorted(cbpri.items())}")
print("by idle LPs at ready time, kind, landing LP, what it displaced:")
for k, n in main.most_common(18):
    w = sorted(waits[k]); print(f"  {n:5d} ({100*n/tot:4.1f}%)  {k[0]:11} {k[1]:15} on {k[2]:20} displacing {k[3]:17} ready->run median {w[len(w)//2]} us p90 {w[len(w)*9//10]}")
print("landing LP by kind (top 14):", [(k, n) for k, n in landing.most_common(14)])
print("preemptions: (callback pri, displaced pri, displaced class):", pre.most_common(8))
print("preemptions although an LP was idle at ready time (idle LPs, landing):", sorted(idle_pre.items()))
print("no LP idle at ready time: (ideal LP's thread at ready time, kind, landing LP), top 14:")
for k, n in busy_rule.most_common(14): print(f"  {n:5d}  {k}")
print("no LP idle, preempted: (priority of the ideal LP's thread at ready time, landing LP), top 10:", by_pri.most_common(10))
print("no LP idle, preempted: (priority, class) displaced on each landing LP (top 5 LPs):")
for cpu, c in sorted(disp_at.items(), key=lambda kv: -sum(kv[1].values()))[:5]: print(f"  LP {cpu}: {sum(c.values())}  {sorted(c.items())}")
