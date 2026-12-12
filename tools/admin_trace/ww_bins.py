# who-wakes window: per 200 ms, wake-ups from idle per CPU (any thread), thread 1660 arrivals, device ISRs (CPU != 0)
import sys, collections
B = 200000
wk = collections.defaultdict(collections.Counter); t16 = collections.defaultdict(collections.Counter)
dev = collections.defaultdict(collections.Counter)
for line in open(sys.argv[1], encoding="utf-8", errors="replace"):
    p = [x.strip() for x in line.split(",")]
    if len(p) < 4 or not p[1].isdigit(): continue
    k = int(p[1]) // B
    if p[0] == "CSwitch" and len(p) > 16:
        cpu = int(p[16])
        if p[8].startswith("Idle") and not p[2].startswith("Idle"):
            wk[k][cpu] += 1
            if p[3] == "1660": t16[k][cpu] += 1
    elif p[0] == "Interrupt" and p[3] != "0":
        dev[k][int(p[3])] += 1
r = lambda c: [(x, n * 5) for x, n in c.most_common(2)]
for k in sorted(wk):
    print(f"{k*0.2:5.1f}s wakes_from_idle {r(wk[k])}  of_them_1660 {r(t16[k])}  device_isr {r(dev[k])}")
