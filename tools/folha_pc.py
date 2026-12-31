"""Folha das fotos da versão de PC: folha_pc.py <saida> <largura> <de> <até> <passo> <roteiro>..."""
import sys, os
from PIL import Image
o, w, a, b, p = sys.argv[1], *map(int, sys.argv[2:6]); N = sys.argv[6:]; T = list(range(a, b + 1, p)); h = w * 3 // 4
s = Image.new('RGB', (w * len(T), h * len(N)))
for y, n in enumerate(N):
    for x, t in enumerate(T):
        f = f'work/host/out_{n}/f{t:05d}.ppm'
        if os.path.exists(f): s.paste(Image.open(f).convert('RGB').resize((w, h)), (x * w, y * h))
s.save(o)
