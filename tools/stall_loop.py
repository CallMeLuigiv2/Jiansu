#!/usr/bin/env python3
"""Run one e15c_diag setting again and again to catch a rare stall (E15d's 300 ms one).

    python tools/stall_loop.py --seconds 7200 --out results/E15d-stall -- <e15c_diag args>

Each pass runs ./build/e15c_diag.exe with the given arguments. Every pass keeps a summary line per
cell (summary.jsonl: pass, local start time, cell, median, p99, max, slow tokens) and all its
records except the per-token ones (passes.jsonl, each with its pass number: slow tokens with their
cause and local time, cell summaries, errors). A pass that fails (non-zero exit, an "error" in its
output, or a timeout) also keeps its whole output as pass-N.jsonl and pass-N.err. Stops after
--seconds, or after --max-failures failures.
"""
import argparse
import json
import os
import subprocess
import sys
import time

EXE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "e15c_diag.exe")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=int, default=7200)
    ap.add_argument("--out", required=True)
    ap.add_argument("--timeout", type=int, default=900, help="seconds per pass")
    ap.add_argument("--max-failures", type=int, default=5)
    ap.add_argument("args", nargs=argparse.REMAINDER)
    a = ap.parse_args()
    args = a.args[1:] if a.args[:1] == ["--"] else a.args
    os.makedirs(a.out, exist_ok=True)
    summary = open(os.path.join(a.out, "summary.jsonl"), "a")
    records = open(os.path.join(a.out, "passes.jsonl"), "a")
    end = time.time() + a.seconds
    n = fails = 0
    while time.time() < end and fails < a.max_failures:
        n += 1
        start = time.strftime("%Y-%m-%d %H:%M:%S")
        t0 = time.time()
        try:
            p = subprocess.run([EXE] + args, capture_output=True, text=True, timeout=a.timeout)
            out, err, code = p.stdout, p.stderr, p.returncode
        except subprocess.TimeoutExpired as e:
            out = e.stdout.decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
            err = (e.stderr.decode(errors="replace") if isinstance(e.stderr, bytes) else (e.stderr or "")) + f"\npass timed out after {a.timeout} s"
            code = None
        except OSError as e:  # the probe could not start: a failed pass
            out, err, code = "", f"could not start {EXE}: {e}", None
        error = None
        cells = 0
        for line in out.splitlines():
            try:
                d = json.loads(line)
            except ValueError:
                continue
            if d.get("test") != "tok":
                records.write(json.dumps({"pass": n, **d}) + "\n")
            if d.get("test") == "tail_cell":
                cells += 1
                summary.write(json.dumps({"pass": n, "start": start, "cell": d["cell"], "tokens": d["tokens"], "median_us": d["median_us"],
                                          "p99_us": d["p99_us"], "max_us": d["max_us"], "slow_tokens": d["slow_tokens"]}) + "\n")
            if d.get("error"):
                error = d["error"]
        failed = code != 0 or error is not None
        summary.write(json.dumps({"pass": n, "start": start, "seconds": round(time.time() - t0, 1), "cells": cells,
                                  "exit_code": code, "error": error}) + "\n")
        summary.flush()
        records.flush()
        if failed:
            fails += 1
            open(os.path.join(a.out, f"pass-{n}.jsonl"), "w").write(out)
            open(os.path.join(a.out, f"pass-{n}.err"), "w").write(err)
            print(f"{start} pass {n} FAILED (exit {code}): {error or err.strip()[-300:]}", flush=True)
    print(f"{time.strftime('%H:%M:%S')} done: {n} passes, {fails} failed", flush=True)
    sys.exit(0)


if __name__ == "__main__":
    main()
