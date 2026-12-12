# E15d smoke runs (30 tokens, made while writing the probes)

- smoke-1, smoke-2, wa4-smoke, concur-smoke, concur-smoke2: before the first Sonnet review. The kernel
  mailbox's "up" phase still contains the copy-in (its "resumed" stamp came after the copy), the
  clock keys have the old names, and the copy cases had no 5 ms margin.
- smoke-3, wa4-smoke2, concur-smoke3: after the first review's fixes, before the second check
  (concur-smoke3 still cleared only the copy marker's first word between cases).

Kept for one comparison only: smoke-1 (copy-in with 4-byte volatile loads) against smoke-2 (16-byte
volatile loads), where the kernel mailbox's up phase, which then held the copy-in, fell from 10.5 to
11.0 us to 5.4 to 5.5 us. Every number in ../NOTES.md comes from the real runs, not from these.
