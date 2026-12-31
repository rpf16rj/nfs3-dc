"""Divide resident.c e ovl0.c em partes para compilar em paralelo: work/generated -> work/gen/"""
import pathlib, re
R = pathlib.Path(__file__).resolve().parent.parent
S, D = R/'work/generated', R/'work/gen'
D.mkdir(exist_ok=True)
for f in ('funcs.h', 'game.h', 'tables.c', 'boot.c'): (D/f).write_bytes((S/f).read_bytes())
for name, n in (('resident', 24), ('ovl0', 8)):
    t = (S/f'{name}.c').read_text(encoding='utf8')
    if name == 'resident':                        # pausa entre operações do memory card: aqui ele está em RAM
        a = t.index('void f_800a1b0c('); b = t.index('< 14;', a); assert b - a < 1500
        t = t[:b] + '< 1;' + t[b + 5:]
    if name == 'ovl0':                            # filmes nativos no Dreamcast
        k = 'const uint32_t fn_ = 0x0203e630u; (void)fn_;\n'; assert t.count(k) == 1
        t = t.replace(k, k + '#ifdef __sh__\n    { extern int rt_movie(PsxCpu *); if (rt_movie(c)) return; }\n#endif\n')
    i = re.search(r'^void \w+\(', t, re.M).start()
    head, fs = t[:i], re.split(r'(?<=\n}\n)\n*(?=void )', t[i:])
    tot = sum(map(len, fs)); parts = [[] for _ in range(n)]; acc = 0
    for f in fs: parts[min(n - 1, acc * n // tot)].append(f); acc += len(f)
    for k, p in enumerate(parts): (D/f'{name}_{k:02d}.c').write_text(head + '\n'.join(p), encoding='utf8', newline='\n')
    print(name, len(fs), 'funções')
