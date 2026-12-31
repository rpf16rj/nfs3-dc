"""Roteiros dirigidos: pista, modo, clima, noite e carro variam com a semente: monkey2.py <semente> <quantas> <vblanks>"""
import random, sys, pathlib
s0, n, vb = map(int, sys.argv[1:4]); R = pathlib.Path(__file__).resolve().parent.parent / 'test'
for s in range(s0, s0 + n):
    r = random.Random(s * 7919); L = [(200, 'start', 8)]
    def keys(t, ks):
        for k in ks: L.append((t, k, 5)); t += 16
        return t
    k = s - s0
    mode = [] if k % 5 == 0 else (['up'] + ['right'] + ['down'] if k % 5 == 4 else ['right'] * (k % 5))
    t = keys(330, mode + (['down'] + ['right'] * (k // 5 % 2)))
    L.append((max(t, 480) + 20, 'start', 8)); t = max(t, 480) + 100
    t = keys(t, ['right'] * k + ['down', 'down'] + ['right'] * (k & 1) + ['down'] + ['right'] * (k >> 1 & 1) + ['down'] + ['right'] * (k >> 2 & 1) + ['down'] + ['right'] * (k >> 1 & 1))
    L.append((t + 20, 'start', 8)); t += 130
    for _ in range(9):
        t = keys(t, r.choice([[], ['right'] * r.randint(1, 9), ['down', 'right'], ['down', 'down', 'right']])); L.append((t + 20, 'start', 8)); t += 140
    t += 500; u = t
    while u < vb:
        d = r.randint(40, 300); L.append((u, r.choice(['cross'] * 9 + ['square']), d + 4)); u += d
    while t < vb:
        L.append((t, r.choice(['left', 'right', 'left', 'right', 'triangle', 'circle', 'l1', 'l2']), r.randint(4, 40))); t += r.randint(40, 200)
    (R / f'mk{s}.txt').write_text('\n'.join(f'{a} {b} {c}' for a, b, c in sorted(L)[:4090]) + '\n', newline='\n')
