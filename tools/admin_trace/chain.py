# Interrupt timestamps are the END of the handler (tested: see results/E15c-trace/NOTES.md).
# Alternating copies: per copy, the CPU loop GPU interrupt -> DPC readies thread 1660 -> it wakes -> runs -> next interrupt
import sys, bisect, statistics as S
a, b = float(sys.argv[2]) * 1e6, float(sys.argv[3]) * 1e6
isr, rdy, cin, cout = [], [], [], []
for line in open(sys.argv[1], encoding="utf-8", errors="replace"):
    p = [x.strip() for x in line.split(",")]
    if len(p) < 4 or not p[1].isdigit(): continue
    t = int(p[1])
    if not (a <= t < b): continue
    if p[0] == "Interrupt" and p[3] == "0" and p[4] == "129": isr.append((t, int(p[2])))
    elif p[0] == "ReadyThread" and len(p) > 5 and p[5] == "1660": rdy.append((t, int(p[8]), p[9] if len(p) > 9 else ""))
    elif p[0] == "CSwitch" and len(p) > 16:
        if p[3] == "1660": cin.append((t, int(p[16]), p[8].startswith("Idle")))
        if p[9] == "1660": cout.append(t)
it = [x[0] for x in isr]; ct = [x[0] for x in cin]
seg = {"isr_end_to_ready": [], "ready_to_run": [], "run": [], "run_end_to_next_isr_end": [], "period": [], "isr_dur": []}
n_dpc = 0
for t, cpu, indpc in rdy:
    if cpu != 0 or not indpc: continue
    n_dpc += 1
    i = bisect.bisect_right(it, t) - 1
    j = bisect.bisect_left(ct, t)
    if i < 0 or j >= len(cin): continue
    rs = cin[j][0]
    k = bisect.bisect_left(cout, rs)
    if k >= len(cout): continue
    re = cout[k]
    m = bisect.bisect_right(it, re)
    if m >= len(it) or it[m] - it[i] > 200: continue
    seg["isr_end_to_ready"].append(t - it[i]); seg["isr_dur"].append(isr[i][1])
    seg["ready_to_run"].append(rs - t); seg["run"].append(re - rs)
    seg["run_end_to_next_isr_end"].append(it[m] - re); seg["period"].append(it[m] - it[i])
dur = (b - a) / 1e6
print(f"window {a/1e6:.1f}-{b/1e6:.1f}s  gpu interrupts on CPU0 {len(isr)/dur:,.0f}/s  readies of 1660 from a DPC on CPU0 {n_dpc/dur:,.0f}/s  chains {len(seg['period'])}")
for k, v in seg.items():
    v = sorted(v); print(f"  {k:22} median {S.median(v):5.1f} us  p10 {v[len(v)//10]:4d}  p90 {v[len(v)*9//10]:4d}")
