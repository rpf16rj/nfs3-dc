"""Ponteiros nos dados do programa que apontam para código sem função traduzida."""
import pathlib, re, struct, sys
R = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(R / 'upstream/src'))
from nfs3psp.program import build
from nfs3psp.profiles import use
from nfs3psp.mips import decode
use('us')
starts = {int(x, 16) for x in re.findall(r'\{0x([0-9a-f]{8})u, ', (R / sys.argv[1] / 'tables.c').read_text())}
mods = build(R / 'work/disc/files')
cases = set()
for m in mods:
    for v in m.jtables.values(): cases |= set(v)
    cases |= m.resume
for m in mods:
    im = m.image; n = 0
    text = [r for q in mods for r in q.text]
    for a in range(im.base, im.base + len(im.data) - 3, 4):
        if any(s <= a < e for s, e in m.text): continue
        v = im.word(a)
        if v & 3 or v in starts or v in cases: continue
        for q in mods:
            if any(s <= v < e for s, e in q.text):
                w = decode(q.image.word(v), v)
                ini = w.op == 'addiu' and w.rt == 29 and w.imm < 0
                nb = [im.word(a + d) for d in (-4, 4) if im.base <= a + d < im.base + len(im.data) - 3]
                viz = sum(x in starts for x in nb)
                if ini or viz: print(m.name, hex(a), '->', q.name, hex(v), w.op, 'prologo' if ini else '', 'vizinhos', viz); n += 1
    print(m.name, 'suspeitos', n)
