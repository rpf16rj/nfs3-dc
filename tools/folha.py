"""Folha de fotos: folha.py <saida> <largura> <rótulo>..."""
import sys, glob, re
from PIL import Image
o, w, n = sys.argv[1], int(sys.argv[2]), sys.argv[3:]
L = [sorted(glob.glob(f'test/{i}_*.png'), key=lambda f: float(re.search(r'_([\d.]+)\.png', f)[1])) for i in n]
h = w * 3 // 4; s = Image.new('RGB', (w * max(map(len, L)), h * len(L)))
for y, r in enumerate(L):
    for x, f in enumerate(r): s.paste(Image.open(f).convert('RGB').resize((w, h)), (x * w, y * h))
s.save(o)
