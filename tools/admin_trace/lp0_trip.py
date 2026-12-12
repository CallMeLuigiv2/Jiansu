# Per-trip timeline on CPU 0: interval between GPU interrupts, ISR time, DPC time, and the rest
import sys, statistics as S
f = sys.argv[1]
phases = {"lp0 from_idle 0-0.8s": (8_750_000, 9_550_000), "lp0 from_idle 1.0-2.9s": (9_750_000, 11_650_000),
          "lp0 warm": (12_800_000, 14_400_000), "lp2 from_idle 0-1.8s": (19_500_000, 21_300_000),
          "lp2 from_idle 1.95-2.85s": (21_450_000, 22_350_000), "lp2 warm": (23_700_000, 24_900_000)}
ev = []  # (t, kind, dur, module)
for line in open(f, encoding="utf-8", errors="replace"):
    p = [x.strip() for x in line.split(",")]
    if len(p) < 6 or not p[1].isdigit(): continue
    if p[0] == "Interrupt" and p[3] == "0": ev.append((int(p[1]), "I", int(p[2]), p[8].split("!")[0], p[4]))
    elif p[0] == "DPC" and p[3] == "0": ev.append((int(p[1]), "D", int(p[2]), p[5].split("!")[0], ""))
ev.sort()
for name, (a, b) in phases.items():
    gi = [e for e in ev if a <= e[0] < b and e[1] == "I" and e[3] == "dxgkrnl.sys"]
    iv = [gi[i + 1][0] - gi[i][0] for i in range(len(gi) - 1)]
    isr = [e[2] for e in gi]
    dp = [e for e in ev if a <= e[0] < b and e[1] == "D"]
    dsum = sum(e[2] for e in dp) / max(1, len(gi))
    oth = [e for e in ev if a <= e[0] < b and e[1] == "I" and e[3] != "dxgkrnl.sys"]
    print(f"{name:24} gpu_ints {len(gi)/((b-a)/1e6):7.0f}/s  interval med {S.median(iv):5.1f} us  isr med {S.median(isr):4.1f} "
          f"p10 {sorted(isr)[len(isr)//10]} p90 {sorted(isr)[len(isr)*9//10]}  dpc/int {len(dp)/max(1,len(gi)):.2f} dpc_us/int {dsum:4.1f}  "
          f"rest {S.median(iv)-S.median(isr)-dsum:5.1f}  vectors {sorted(set(e[4] for e in gi))} other_isr {len(oth)}")
