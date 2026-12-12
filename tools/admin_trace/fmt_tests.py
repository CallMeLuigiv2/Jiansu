# Two facts about xperf's text dump (-a dumper), tested on one window before any number is taken:
# 1. Interrupt and DPC TimeStamps mark the END of the handler. A DPC cannot start while an interrupt
#    handler runs on the same CPU (it runs only once the CPU drops below the interrupt's level), so
#    count DPC starts that would fall strictly inside a handler on the same CPU under each reading.
# 2. A CSwitch's IdealProc belongs to the OLD (switched-out) thread: per thread, count the IdealProc
#    values seen when it is switched out and when it is switched in.
# usage: fmt_tests.py dump.txt T0_s T1_s TID [TID ...]
import sys, bisect, collections
f, a, b, tids = sys.argv[1], float(sys.argv[2]) * 1e6, float(sys.argv[3]) * 1e6, sys.argv[4:]
isr = collections.defaultdict(list); dpc = []
as_old = collections.defaultdict(collections.Counter); as_new = collections.defaultdict(collections.Counter)
for line in open(f, encoding="utf-8", errors="replace"):
    p = [x.strip() for x in line.split(",")]
    if len(p) < 6 or not p[1].isdigit(): continue
    t = int(p[1])
    if not (a <= t < b): continue
    if p[0] == "Interrupt": isr[int(p[3])].append((t, int(p[2])))
    elif p[0] == "DPC": dpc.append((t, int(p[2]), int(p[3])))
    elif p[0] == "CSwitch" and len(p) > 17:
        as_old[p[9]][p[17]] += 1; as_new[p[3]][p[17]] += 1
def inside(cpu, x, starts, ends, margin):  # strictly inside, by more than `margin` us from the handler's end
    i = bisect.bisect_right(starts[cpu], x) - 1
    return i >= 0 and starts[cpu][i] < x < ends[cpu][i] - margin
for reading in ("start", "end"):
    starts, ends = {}, {}
    for cpu, v in isr.items():
        iv = sorted((t, t + d) if reading == "start" else (t - d, t) for t, d in v)
        starts[cpu] = [s for s, _ in iv]; ends[cpu] = [e for _, e in iv]
    n = [sum(1 for t, d, cpu in dpc if cpu in starts and inside(cpu, t if reading == "start" else t - d, starts, ends, m))
         for m in (0, 1)]
    print(f"timestamps read as handler {reading} times: {n[0]:,} of {len(dpc):,} DPCs would start inside an interrupt handler "
          f"on their CPU; {n[1]:,} more than 1 us before its end (the dump rounds to whole microseconds)")
for tid in tids:
    print(f"thread {tid}: IdealProc when switched out {dict(as_old[tid].most_common(4))}; when switched in {dict(as_new[tid].most_common(4))}")
one_old = sum(1 for t, c in as_old.items() if sum(c.values()) >= 100 and len(c) == 1 and t != "0")
one_new = sum(1 for t, c in as_new.items() if sum(c.values()) >= 100 and len(c) == 1 and t != "0")
busy = sum(1 for t, c in as_old.items() if sum(c.values()) >= 100 and t != "0")
print(f"threads with >= 100 switches: {busy}; with one IdealProc value when switched out: {one_old}; when switched in: {one_new}")
