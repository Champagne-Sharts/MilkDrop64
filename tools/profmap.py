#!/usr/bin/env python3
import sys, bisect
syms = []
for l in open(sys.argv[2]):
    p = l.split()
    if len(p) >= 3 and p[-2].lower() in "tw":
        syms.append((int(p[0], 16), p[-1]))
syms.sort(); addrs = [a for a, _ in syms]
tot = {}; n = 0
for l in open(sys.argv[1]):
    a, c = l.split(); a = int(a, 16); c = int(c); n += c
    i = bisect.bisect_right(addrs, a) - 1
    name = syms[i][1] if i >= 0 else "?"
    tot[name] = tot.get(name, 0) + c
for k, v in sorted(tot.items(), key=lambda t: -t[1])[:18]:
    print("%5.1f%% %s" % (100.0 * v / n, k))
