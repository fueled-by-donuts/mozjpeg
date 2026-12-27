#!/usr/bin/env python3
"""part.py <raw.tsv> <rounds> <cpu> <old program> <new program> -- "arguments" ...
Alternated rounds, a fresh process for each run, all on one CPU. Every output is hashed in every round."""
import statistics as st, subprocess, sys
a = sys.argv[1:]; i = a.index("--"); raw, n, cpu = open(a[0], "a"), int(a[1]), a[2]; exe = a[3:i]
for case in a[i + 1:]:
    t = [[], []]; whole = [[], []]; seen = set()
    for k in range(n):
        for j in (0, 1) if k % 2 == 0 else (1, 0):
            o = subprocess.run(["taskset", "-c", cpu, exe[j], *case.split()], capture_output=True, text=True, check=True).stdout.split()
            t[j].append(float(o[0])); whole[j].append(float(o[1])); seen.add(o[2]); print(case, k, ["old", "new"][j], *o, sep="\t", file=raw, flush=True)
    f = lambda x: (lambda q: f"{st.median(x[0]):.2f} -> {st.median(x[1]):.2f}, {st.median(q):.2f}x (rounds {min(q):.2f}-{max(q):.2f})")([p / q for p, q in zip(*x)])
    print(f"{case}: function {f(t)}; whole write in ms {f(whole)}; {'same bytes' if len(seen) == 1 else 'BYTES DIFFER'}")
