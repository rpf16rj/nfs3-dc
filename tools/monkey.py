"""Roteiros aleatórios para a versão de PC: monkey.py <semente inicial> <quantos> <vblanks>  -> test/mk<N>.txt"""
import random, sys, pathlib
s0, n, vb = map(int, sys.argv[1:4]); R = pathlib.Path(__file__).resolve().parent.parent / 'test'
for s in range(s0, s0 + n):
    r = random.Random(s); L = [(330, 'start', 8), (460, 'start', 8), (590, 'start', 8)]; t = 620
    # menus: algumas escolhas ao acaso em cada tela, depois avança; pausa e volta durante a corrida
    while t < vb:
        for _ in range(r.randint(5, 9)):
            for _ in range(r.randint(0, 6)):
                L.append((t, r.choice(['up', 'down', 'down', 'left', 'right', 'right', 'right']), 5)); t += 14
            L.append((t, r.choice(['start', 'start', 'start', 'cross']), 6)); t += r.randint(60, 140)
        run = r.randint(2500, 6000); e = t + run
        u = t
        while u < e:
            d = r.randint(20, 200); L.append((u, r.choice(['cross'] * 6 + ['square']), d + 4)); u += d
        u = t
        while u < e:
            L.append((u, r.choice(['left', 'right', 'left', 'right', 'triangle', 'circle', 'l1', 'l2', 'r1', 'up']), r.randint(4, 60))); u += r.randint(30, 160)
        t = e
        for _ in range(r.randint(1, 3)): L.append((t, 'start', 5)); t += 60; L.append((t, r.choice(['down', 'up']), 5)); t += 20; L.append((t, 'cross', 5)); t += 90
    (R / f'mk{s}.txt').write_text('\n'.join(f'{a} {b} {c}' for a, b, c in sorted(L)[:4090]) + '\n', newline='\n')
