# From out-ww-table.txt: how close the trace's wake-ups from idle plus device interrupts come to
# who_wakes' own interrupt count, per row, and the GPU scheduler thread's share of the wake-ups.
import sys
for l in open(sys.argv[1]):
    if not l.startswith("|") or l.startswith("| kind"): continue
    k, lp, ww, wk, sched, dev = [x.strip() for x in l.split("|")[1:-1]]
    f = lambda x: int(x.replace(",", ""))
    share = f"{100 * f(sched) / f(wk):5.1f} %" if f(wk) else "    -"
    print(f"{k:28} LP {lp:3}  (wake-ups + device interrupts) / who_wakes {100 * (f(wk) + f(dev)) / f(ww):5.1f} %   scheduler thread's share of wake-ups {share}")
