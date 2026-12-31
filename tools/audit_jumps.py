"""Saltos por tabela cujo destino o tradutor não cobriu: python tools/audit_jumps.py"""
import json, pathlib, re, sys
R = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(R / 'upstream/src'))
from nfs3psp import analysis, image
from nfs3psp.program import build
from nfs3psp.profiles import use
use('us')
p = build(str(R / 'work/disc/files'))
starts = set(int(x, 16) for x in re.findall(r'\{0x([0-9a-f]{8})u, ', (R / 'work/gen/tables.c').read_text()))
cases: dict[int, set[int]] = {}
for f in ('resident', 'ovl0'):
    t = (R / f'work/generated/{f}.c').read_text(encoding='utf8')
    for m in re.finditer(r'switch \(j_\) \{(.*?)\}', t, re.S):
        s = {int(x, 16) for x in re.findall(r'case 0x([0-9a-f]+)u', m[1])}
        for x in s: cases.setdefault(x, set()).update(s)
bad: dict[str, set[int]] = {}
mods = p if isinstance(p, (list, tuple)) else getattr(p, 'modules', p)
for m in (mods.values() if isinstance(mods, dict) else mods):
    tabs = analysis.find_jump_tables(m.image, m.text)
    for pc, ts in tabs.items():
        miss = {t for t in ts if t not in starts and not any(t in cases.get(o, ()) for o in ts)}
        if miss: bad.setdefault(m.name, set()).update(miss); print(m.name, hex(pc), len(ts), 'faltam', [hex(x) for x in sorted(miss)])
print({k: [hex(x) for x in sorted(v)] for k, v in bad.items()})
