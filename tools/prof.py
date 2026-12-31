"""Soma o último [PROF] do log por função: prof.py <log> <nm -nC> [quantas]"""
import re, sys, bisect, collections
t = open(sys.argv[1], errors="replace").read()
B = re.split(r"\[PROF\] (?=\d+ samples)", t); b = [x for x in B[1:] if x.count("[PROF]") > 3][-1]; b = b.split("[STAT]")[0]
b = re.sub(r"\r?\n(?!\[)", "", b)
c = [(int(a, 16), int(n)) for a, n in re.findall(r"\b(8c[0-9a-f]{6}):(\d+)", b)]
S = [(int(l[:8], 16), l[11:].strip()) for l in open(sys.argv[2]) if len(l) > 11 and l[9] in "tTwW"]; A = [a for a, _ in S]
d = collections.Counter()
for a, n in c: d[S[bisect.bisect_right(A, a) - 1][1]] += n
s = sum(d.values()); print(b.split("\n")[0][:60], "| listadas", s)
for k, n in d.most_common(int(sys.argv[3]) if len(sys.argv) > 3 else 40): print(f"{100*n/s:5.1f} {k[:110]}")
