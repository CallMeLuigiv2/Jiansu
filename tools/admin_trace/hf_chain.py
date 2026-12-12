# Interrupt timestamps are the END of the handler (tested: see results/E15c-trace/NOTES.md).
# host_func per layer: GPU interrupt -> DPC readies CUDA thread X -> X runs -> X readies callback -> callback runs
import sys, bisect, collections, statistics as S
f, CB, a, b = sys.argv[1], sys.argv[2], float(sys.argv[3]) * 1e6, float(sys.argv[4]) * 1e6
isr = []; isr_dur = []; rdy = collections.defaultdict(list); cin = collections.defaultdict(list)
for line in open(f, encoding="utf-8", errors="replace"):
    p = [x.strip() for x in line.split(",")]
    if len(p) < 6 or not p[1].isdigit(): continue
    t = int(p[1])
    if not (a <= t < b): continue
    if p[0] == "Interrupt" and p[3] == "0" and p[4] == "129": isr.append(t); isr_dur.append(int(p[2]))
    elif p[0] == "ReadyThread" and len(p) > 9: rdy[p[5]].append((t, p[3], p[2].split("(")[0].strip(), bool(p[9]), int(p[8])))
    elif p[0] == "CSwitch" and len(p) > 16: cin[p[3]].append(t)
seg = collections.defaultdict(list); readier_x = collections.Counter(); x_by = collections.Counter()
for t, rtid, rproc, indpc, rcpu in rdy[CB]:
    readier_x[(rproc, rtid)] += 1
    xr = [e for e in rdy.get(rtid, []) if e[0] <= t]
    if not xr: continue
    xt, _, xproc, xdpc, xcpu = xr[-1]
    x_by[("DPC" if xdpc else xproc, xcpu)] += 1
    if not xdpc: continue
    xi = bisect.bisect_right(cin[rtid], xt); ci = bisect.bisect_right(cin[CB], t)
    ii = bisect.bisect_right(isr, xt) - 1
    if xi >= len(cin[rtid]) or ci >= len(cin[CB]) or ii < 0 or t - xt > 500: continue  # chains over 500 us dropped
    seg["1 isr_end_to_X_ready"].append(xt - isr[ii]); seg["2 X_ready_to_run"].append(cin[rtid][xi] - xt)
    seg["3 X_run_to_callback_ready"].append(t - cin[rtid][xi]); seg["4 callback_ready_to_run"].append(cin[CB][ci] - t)
    seg["total isr_end_to_callback_run"].append(cin[CB][ci] - isr[ii])
    seg["0 handler (the one before the chain)"].append(isr_dur[ii])
    seg["total handler_start_to_callback_run"].append(cin[CB][ci] - isr[ii] + isr_dur[ii])
print("callback readied by:", readier_x.most_common(3)); print("that thread readied by:", x_by.most_common(4))
v = sorted(isr_dur)
print(f"  all GPU interrupts (vector 129) on CPU 0 in the window: n {len(v)}  handler median {S.median(v):.1f} us  p10 {v[len(v)//10]}  p90 {v[len(v)*9//10]}")
for k in sorted(seg):
    v = sorted(seg[k]); print(f"  {k:30} n {len(v):5d} median {S.median(v):5.1f} us  p10 {v[len(v)//10]}  p90 {v[len(v)*9//10]}")
