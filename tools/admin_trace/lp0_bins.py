# LP 0 probe window: per 100 ms, CPU 0 ISRs (count, mean us), DPCs (count, mean us), probe thread switches
import sys, collections, statistics
f = sys.argv[1]; B = 100000
bins = collections.defaultdict(lambda: collections.defaultdict(list))
probe_cpu = collections.defaultdict(collections.Counter)
perf = []
for line in open(f, encoding="utf-8", errors="replace"):
    p = [x.strip() for x in line.split(",")]
    if len(p) < 4 or not p[1].isdigit(): continue
    ev, t = p[0], int(p[1]); k = t // B
    if ev == "Interrupt" and p[3] == "0":
        bins[k]["isr"].append(int(p[2])); bins[k]["isr_mod"].append(p[8].split("!")[0])
    elif ev == "DPC" and p[3] == "0":
        bins[k]["dpc"].append(int(p[2])); bins[k]["dpc_mod"].append(p[5].split("!")[0])
    elif ev == "CSwitch":
        newp, oldp, cpu = p[2], p[8], int(p[16])
        if newp.startswith("lp0_poll.exe"): probe_cpu[k][cpu] += 1
        if cpu == 0 and oldp.startswith("lp0_poll.exe"): bins[k]["probe_out"].append(1)
    elif ev == "PowerProcessorPerfState":
        perf.append(line.strip()[:160])
for k in sorted(bins):
    b = bins[k]; isr = b["isr"]; dpc = b["dpc"]
    if not isr: continue
    mods = collections.Counter(b["isr_mod"]).most_common(1)[0][0]
    dm = collections.Counter(b["dpc_mod"]).most_common(2)
    print(f'{k/10:6.1f}s isr {len(isr)*10:6d}/s mean {statistics.mean(isr):5.1f} med {statistics.median(isr):4.0f} [{mods}] | dpc {len(dpc)*10:6d}/s mean {statistics.mean(dpc) if dpc else 0:4.1f} {dm} | probe on {dict(probe_cpu[k].most_common(2))} out_cpu0 {len(b["probe_out"])*10}')
print("perf events:", len(perf)); print("\n".join(perf[:5]))
