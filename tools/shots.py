"""junta as fotos da janela: shots.py <nome> <largura> <colunas>"""
import sys, glob, re
from PIL import Image, ImageDraw
n, W, C = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]); H = W*3//4
fs = sorted(glob.glob(f'test/{n}_*.png'), key=lambda f: float(re.search(r'_([\d.]+)\.png$', f)[1]))
o = Image.new('RGB', (W*min(C, len(fs)), H*((len(fs)+C-1)//C)))
for i, f in enumerate(fs):
    m = Image.open(f).convert('RGB'); m = m.crop((0, 30, m.width, m.height)).resize((W, H)); ImageDraw.Draw(m).text((4, 4), f.split('_')[-1], fill=(255,255,0)); o.paste(m, (i%C*W, i//C*H))
o.save('test/_f.png'); print(o.size)
