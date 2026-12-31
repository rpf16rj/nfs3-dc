"""Folha de fotos: sheet.py <pasta> <largura> <colunas> [inicio] [fim] [passo] -> test/_f.png"""
import sys, pathlib, re
from PIL import Image, ImageDraw
R = pathlib.Path(__file__).resolve().parent.parent
d, W, C = R/sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
a = [int(x) for x in sys.argv[4:]] + [None]*3
fs = [f for f in sorted(d.glob('f*.ppm')) if (a[0] is None or int(re.sub(r'\D','',f.stem)) >= a[0]) and (a[1] is None or int(re.sub(r'\D','',f.stem)) <= a[1])]
if a[2]: fs = fs[::a[2]]
H = W*3//4
s = Image.new('RGB', (W*C, H*((len(fs)+C-1)//C)))
for i, f in enumerate(fs):
    im = Image.open(f).convert('RGB').resize((W, H)); ImageDraw.Draw(im).text((2,2), f.stem, fill=(255,255,0))
    s.paste(im, (i%C*W, i//C*H))
s.save(R/'test/_f.png'); print(s.size, len(fs))
