# Per who_wakes kind: who_wakes' interrupt rate on its top non-0 LPs vs the trace's wake-ups from idle on them
import sys, json, collections
W = [("idle", 30.4, 32.2), ("round_trips", 32.8, 34.6), ("write_each_submitted", 35.0, 37.0),
     ("kernel_each_submitted", 37.4, 39.2), ("kernels_64_batched", 39.8, 41.6), ("kernels_64_batched_events", 42.2, 44.0),
     ("copies_64_batched_d2h_only", 44.6, 46.4), ("copies_64_batched_d2h_h2d", 46.8, 48.8),
     ("poll_kernel_trips", 49.4, 51.2), ("write_each_submitted#2", 51.8, 53.6), ("idle#2", 54.2, 56.8)]
ww = []
for l in open("who-wakes.jsonl"):
    d = json.loads(l)
    if d["test"] == "who_wakes": ww.append(d)
cnt = {n: [collections.Counter(), collections.Counter(), collections.Counter()] for n, _, _ in W}
for line in open(sys.argv[1], encoding="utf-8", errors="replace"):
    p = [x.strip() for x in line.split(",")]
    if len(p) < 4 or not p[1].isdigit(): continue
    t = int(p[1]) / 1e6
    for n, a, b in W:
        if a <= t < b: break
    else: continue
    if p[0] == "CSwitch" and len(p) > 16 and p[8].startswith("Idle") and not p[2].startswith("Idle"):
        cnt[n][0][int(p[16])] += 1
        if p[3] == "1660": cnt[n][1][int(p[16])] += 1
    elif p[0] == "Interrupt": cnt[n][2][int(p[3])] += 1
print("| kind | LP | who_wakes interrupts/s | trace: wake-ups from idle/s | of them dxgmms2 thread/s | trace: device interrupts/s |")
for (n, a, b), d in zip(W, ww):
    ints = d["interrupts_per_s"]; dur = b - a
    for lp in sorted((k for k in ints if k != "0"), key=lambda k: -ints[k])[:2]:
        c = int(lp)
        print(f"| {n} | {c} | {ints[lp]:,} | {cnt[n][0][c]/dur:,.0f} | {cnt[n][1][c]/dur:,.0f} | {cnt[n][2][c]/dur:,.0f} |")
