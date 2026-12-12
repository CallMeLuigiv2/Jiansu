# Who readies the graphics scheduler thread (System 1660) in each who_wakes kind
import sys, collections
W = [("round_trips", 32.8, 34.6), ("write_each_submitted", 35.0, 37.0), ("kernel_each_submitted", 37.4, 39.2),
     ("kernels_64_batched", 39.8, 41.6), ("kernels_64_batched_events", 42.2, 44.0), ("copies_64_batched_d2h_only", 44.6, 46.4),
     ("copies_64_batched_d2h_h2d", 46.8, 48.8), ("poll_kernel_trips", 49.4, 51.2), ("write_each_submitted#2", 51.8, 53.6)]
SEND, DONE, OTHER = "send", "done", "other"
c = {n: collections.Counter() for n, _, _ in W}
for line in open(sys.argv[1], encoding="utf-8", errors="replace"):
    p = [x.strip() for x in line.split(",")]
    if p[0] != "ReadyThread" or len(p) < 10 or p[5] != "1660" or not p[1].isdigit(): continue
    t = int(p[1]) / 1e6
    for n, a, b in W:
        if a <= t < b:
            who = DONE if p[9] else (SEND if p[2].startswith("who_wakes") else OTHER)
            c[n][who] += 1 / (b - a)
            break
print("| kind | readied by our submitting thread /s | by the GPU interrupt's DPC /s | other /s |")
for n, a, b in W:
    d = c[n]
    print(f"| {n} | {d[SEND]:,.0f} | {d[DONE]:,.0f} | {d[OTHER]:,.0f} |")
