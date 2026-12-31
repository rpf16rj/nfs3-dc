"""Tela da VMU (letras do logo do jogo), ícone do save e imagem DreamColor. Rode tools/arte.py antes.
Grava src/dc_vmu_art.h, src/dc_vmu_icon.h, dreamcolor_vmu/ e a prévia test/_f.png."""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np
from PIL import Image, ImageEnhance, ImageDraw
import vmu_out
z = Image.open('art/faixa.png').convert('L').crop((40, 28, 1645, 202)); a = np.asarray(z) > 127
col = a.any(0); cuts = []; s = None                                      # cada letra = um bloco de colunas
for x, v in enumerate(list(col) + [False]):
    if v and s is None: s = x
    elif not v and s is not None:
        if x - s > 40: cuts.append((s, x))
        s = None
print(len(cuts), 'letras')
G = np.zeros((32, 48), int)
def letra(k, x, y, w, h, lim=.5):
    c = z.crop((cuts[k][0], 0, cuts[k][1], z.height)); c = c.crop(c.getbbox()).resize((w, h), Image.BOX)
    c = np.asarray(c).astype(float) / 255; m = c > lim; r = slice(1, w - 1)
    furo = {3: .93, 5: .93, 6: .93, 8: .93, 11: .93, 0: .8}.get(k)           # D O R P D N: abre o miolo, que some na redução
    if furo:
        i = [2] if w < 7 else [3, 4]
        for q in (i if k else range(1, w - 1)): m[2:-2, q] &= c[2:-2, q] > (furo if k else .55)
    G[y:y + h, x:x + w] |= m.astype(int)
x = 1
for i, k in enumerate(range(7)): letra(k, x, 1, 5, 12); x += 6 + (4 if i == 3 else 0)
for i, k in enumerate(range(7, 12)): letra(k, 2 + i * 9, 16, 8, 15)
# retoque: diagonal do N, pé do O e barriga do P, que a redução comeu
G[1:13, 1:6] = 0; G[1:13, 1] = G[1:13, 5] = 1; G[1:5, 2] = 1; G[4:9, 3] = 1; G[8:13, 4] = 1
G[11:13, 35:40] = 1; G[24, 11:19] = 1; G[25, 11:18] = 1; G[26, 14:19] = 0
g = G.tolist()
T = 'Need for Speed III'
h = vmu_out.write_header('src/dc_vmu_art.h', g, 'k_vmu_lcd', T)
vmu_out.write_dreamcolor('dreamcolor_vmu', 'NFS3_DC', h, 'art/vmu_dreamcolor_arte.png', 'art')
L = Image.open('art/logo.png'); F = Image.open('art/openmenu.png').convert('RGB')
ic = Image.new('RGB', (512, 512), (8, 10, 48))
car = F.crop((34, 138, 234, 240)).resize((512, 272), Image.LANCZOS); ic.paste(ImageEnhance.Brightness(car).enhance(1.15), (0, 240))
for n, (k, cor) in enumerate(((0, (240, 80, 96)), (4, (232, 232, 248)), (7, (96, 168, 248)))):      # N F S, nas cores do logo
    c = z.crop((cuts[k][0], 0, cuts[k][1], z.height)); c = c.crop(c.getbbox()).resize((144, 208), Image.LANCZOS)
    ic.paste(cor, (24 + n * 160, 16), c)
ic.save('art/vmu_icon_src.png')
i1 = vmu_out.write_icon_header('src/dc_vmu_icon.h', 'art/vmu_icon_src.png', T)
vmu_out.write_mono_preview(g, 'art/vmu_mono_preview.png')
P = Image.new('RGB', (1000, 330)); P.paste(Image.open('art/vmu_mono_preview.png').resize((480, 320), 0), (0, 0)); P.paste(i1.resize((256, 256), 0), (490, 0)); P.paste(Image.open('art/vmu_dreamcolor_preview.png'), (755, 0)); P.save('test/_f.png')
print(f'hash 0x{h:08X}')
