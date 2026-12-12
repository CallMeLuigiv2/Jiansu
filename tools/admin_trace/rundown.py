# A thread's start module and base priority, from the trace's thread rundown (T-DCStart) at its start.
# Prints the module only (no address), and the process only if it is System; other processes print as "other".
# usage: rundown.py dump.txt TID [TID ...]
import sys
f, tids = sys.argv[1], set(sys.argv[2:])
for line in open(f, encoding="utf-8", errors="replace"):
    p = [x.strip() for x in line.split(",")]
    if p[0] in ("T-DCStart", "T-Start") and len(p) > 14 and p[3] in tids:
        proc = "System" if p[2].startswith("System") else "other"
        print(f"{p[0]}: thread {p[3]}, process {proc}, base priority {p[10]}, start module {p[14].split('!')[0]}")
