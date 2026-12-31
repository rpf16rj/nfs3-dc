"""formato dos filmes lidos do disco: strinfo.py <imagem .bin de setores 2352> <lba> ..."""
import sys, struct
f = open(sys.argv[1], 'rb')
for l in sys.argv[2:]:
    l = int(l); print('lba', l)
    for i in range(24):
        f.seek((l+i)*2352); s = f.read(2352); h = s[16:24]; d = s[24:]
        if h[2] & 4: print(i, 'audio', h.hex()); continue
        v = struct.unpack('<HHHHIIHHHHHHHHI', d[:36]) if len(d) > 36 else 0
        if i < 14 or v[2] == 0: print(i, h.hex(), [hex(x) for x in v])
