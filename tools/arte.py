"""Arte a partir da própria tela de título do disco (work/host/out_rmb/f00200.ppm) e de um quadro de corrida:
art/logo.png (logo com transparência), art/vmu_dreamcolor_arte.png (240x210), art/openmenu.png (256x256)."""
import glob, sys
import numpy as np
from PIL import Image, ImageFilter, ImageEnhance, ImageDraw
T = Image.open('work/host/out_rmb/f00200.ppm').convert('RGB').resize((1920, 1440), Image.LANCZOS)
L = T.crop((90, 262, 1850, 972))
a = np.asarray(L).astype(float); m = a.max(2); g = a[..., 1]
al = np.clip((np.maximum(m * .42, g * 1.25) - 44) / 38, 0, 1)            # o fundo é azul-escuro, quase sem verde
A = Image.fromarray((al * 255).astype('u1')).filter(ImageFilter.GaussianBlur(1.2))
# miolo escuro das letras e das faixas entra no logo: fecha os buracos pequenos
B = A.point(lambda v: 255 if v > 110 else 0).filter(ImageFilter.MaxFilter(17)).filter(ImageFilter.MinFilter(17))
L.putalpha(Image.fromarray(np.maximum(np.asarray(A), (np.asarray(B.filter(ImageFilter.GaussianBlur(1.5))) * .98).astype('u1'))))
L = L.crop(L.getbbox()); L.save('art/logo.png'); print(L.size)
F = Image.open(sys.argv[1]).convert('RGB').resize((1280, 960), Image.LANCZOS)
def comp(w, h, out, cx, zoom, ly):
    s = 4; W, H = w * s, h * s
    ch = int(960 / zoom); cw = ch * w // h; x0 = max(0, min(1280 - cw, cx - cw // 2)); y0 = 960 - ch - int(sys.argv[2])
    bg = F.crop((x0, y0, x0 + cw, y0 + ch)).resize((W, H), Image.LANCZOS)
    sh = np.ones((H, W, 1)); yy = np.linspace(0, 1, H)[:, None, None]; sh = sh * np.clip(.35 + yy * 1.1, 0, 1)
    bg = Image.fromarray((np.asarray(bg) * sh).astype('u1'))
    lw = int(W * .95); lo = L.resize((lw, L.height * lw // L.width), Image.LANCZOS)
    d = Image.new('RGBA', bg.size); p = ((W - lw) // 2, int(H * ly)); d.paste((0, 0, 20, 230), (p[0], p[1] + 6, p[0] + lo.width, p[1] + 6 + lo.height), lo.getchannel('A'))
    bg = bg.convert('RGBA'); bg.alpha_composite(d.filter(ImageFilter.GaussianBlur(12))); bg.alpha_composite(lo, p)
    r = bg.convert('RGB').resize((w, h), Image.LANCZOS); r = ImageEnhance.Sharpness(ImageEnhance.Contrast(r).enhance(1.08)).enhance(1.4); r.save(out); return r
a = comp(240, 210, 'art/vmu_dreamcolor_arte.png', 590, float(sys.argv[3]), .05); b = comp(256, 256, 'art/openmenu.png', 590, float(sys.argv[3]), .07)
P = Image.new('RGB', (1100, 420)); P.paste(a.resize((480, 420), 1), (0, 0)); P.paste(b.resize((420, 420), 1), (500, 0)); P.save('test/_f.png')
# letras para a tela de 1 bit: preenchimento claro sobre a faixa preta
r = np.asarray(L.convert('RGB')).astype(float).max(2); y0, y1 = int(.335 * L.height), int(.605 * L.height)
M = np.zeros(r.shape, 'u1'); b = r[y0:y1]; k = np.asarray(Image.fromarray(b.astype('u1')).filter(ImageFilter.GaussianBlur(45))).astype(float)
M[y0:y1] = (b > np.maximum(62, k * .82)) * 255
M = np.asarray(Image.fromarray(M).filter(ImageFilter.MedianFilter(9)))
t = np.zeros((*M.shape, 4), 'u1'); t[..., 1] = 40; t[..., 3] = 0; t[M > 0] = (255, 230, 0, 255); Image.fromarray(t).save('art/letras.png')
z = Image.fromarray(M[y0 - 10:y1 + 10]); z = z.transform((z.width + 130, z.height), Image.AFFINE, (1, -.53, 0 + z.height * .53 - 0, 0, 1, 0)); z.save('art/faixa.png'); print(z.size)
