"""Código traduzido de funções, sem o vaivém de registradores: fn.py <end> [end...]; c:<end> = quem chama"""
import re, sys
T = open('work/generated/resident.c', encoding='utf8').read() + open('work/generated/ovl0.c', encoding='utf8').read()
for a in sys.argv[1:]:
    if a[:2] == 'c:':
        s = set()
        for m in re.finditer(r'_' + a[2:] + r'\(c\)', T): i = T.rfind('\nvoid ', 0, m.start()); s.add(T[i + 6:T.index('(', i)])
        print(a, sorted(s)); continue
    i = T.index(f'_{a}(PsxCpu *restrict c)'); e = T.index('\n}\n', i)
    print(re.sub(r'c->r\[\d+\] = r\d+; ?|r\d+ = c->r\[\d+\]; ?|uint32_t r1 = .*\n|    ram_w32o\(r29, \d+, r(1[6-9]|2\d|3\d)\);\n|    r(1[6-9]|2\d|3\d) = ram_r32o\(r29, \d+\);\n', '', T[i:e]))
