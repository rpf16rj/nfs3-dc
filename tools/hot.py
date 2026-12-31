"""endereços quentes de uma função: hot.py <nome> <função>"""
import re, sys
n, f = sys.argv[1:3]
t = open(f'test/{n}.log', errors='replace').read(); b = re.sub(r'\r?\n(?!\[)', '', t[t.rindex('samples'):])
S = [(int(l[:8], 16), l[11:].strip()) for l in open(f'test/{n}.nm') if len(l) > 11 and l[9] in 'tTwW']
i = [k for k, (a, s) in enumerate(S) if s == f][0]; a, e = S[i][0], next(x for x, _ in S[i+1:] if x > S[i][0])
for x, c in sorted({int(x, 16): int(y) for x, y in re.findall(r'(8c[0-9a-f]{6}):(\d+)', b)}.items()):
    if a - 15 <= x < e: print(hex(x), c)
