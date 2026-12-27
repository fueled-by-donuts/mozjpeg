#!/usr/bin/env python3
"""ab.py <raw.tsv> <rounds> <cpu> old=<libdir> new=<libdir> -- "file width format reps" ...
Alternated rounds, a fresh process for each run, all on one CPU. Every output is hashed in every round."""
import os, statistics as st, subprocess, sys
a = sys.argv[1:]; i = a.index("--"); raw, n, cpu = open(a[0], "a"), int(a[1]), a[2]; libs = [x.split("=", 1) for x in a[3:i]]
exe = os.path.join(os.path.dirname(os.path.abspath(__file__)), "resize")
for case in a[i + 1:]:
    f, w, m, r = case.split(); t = {k: [] for k, _ in libs}; seen = set()
    for k in range(n):
        for name, d in libs if k % 2 == 0 else libs[::-1]:
            o = subprocess.run(["taskset", "-c", cpu, exe, f, w, m, r], env=dict(os.environ, LD_LIBRARY_PATH=d), capture_output=True, text=True, check=True).stdout.split()
            t[name].append(float(o[0])); seen.add(o[2]); print(case, k, name, *o, sep="\t", file=raw, flush=True)
    old = t[libs[0][0]]
    for name, _ in libs[1:]:
        q = [x / y for x, y in zip(old, t[name])]
        print(f"{os.path.basename(f)} -> {w}px {m}: {st.median(old):.2f} ms -> {st.median(t[name]):.2f} ms, {st.median(q):.2f}x (rounds {min(q):.2f}-{max(q):.2f}), {'same bytes' if len(seen) == 1 else 'BYTES DIFFER'}")
