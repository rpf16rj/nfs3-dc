"""mkshots.py <primeira semente> <quantas>: uma linha de fotos por execução -> test/_mk.png"""
from PIL import Image
import glob, sys
a, n = int(sys.argv[1]), int(sys.argv[2])
W = Image.new('RGB', (1600, 120 * n))
for j in range(n):
    for i, x in enumerate(sorted(glob.glob(f'work/host/out_mk{a+j}/f*.ppm'))[1:11]): W.paste(Image.open(x).resize((160, 120)), (i * 160, j * 120))
W.save('test/_mk.png')
