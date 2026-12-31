"""Resumo dos engasgos por trecho: engasgos.py <log>...  (build com -DDC_LOG -DDC_HITCH)"""
import re, sys
for n in sys.argv[1:]:
    t = open(f'test/{n}.log', encoding='utf-8', errors='replace').read().replace('\r', '').replace('\n', '')
    print('==', n, re.findall(r'input.txt: \d+', t))
    for m in re.finditer(r'\[HITCH\] vb=(\d+) n=(\d+) gt50=(\d+) gt75=(\d+) peak=(\d+) at=\d+ gpu=(\d+) cd=\d+/(\d+) audio=(\d+) wait=(\d+) tex=(\d+) cdwait=(\d+) vmreads=(\d+)/(\d+)', t):
        v = list(map(int, m.groups()))
        if v[0] > 1500: print(f'vb {v[0]:5} q {v[1]:3} >50 {v[2]:2} >75 {v[3]:2} pico {v[4]//1000:4} ms gpu {v[5]//1000:3} cd {v[6]//1000:3} som {v[7]//1000:2} pvr {v[8]//1000:2} tex {v[9]:3} espera {v[10]//1000:4} | vram {v[11]:6} /q pior, {v[12]:7} /2s')
    e = [(int(a), int(b), int(c)//1000) for a, b, c in re.findall(r'\[ESPERA\] vb=(\d+) off=(\d+) us=(\d+)', t) if int(a) > 1700]
    print('esperas', len(e), e[:40])
    d = [(int(a), int(b)>>16) for a, b in re.findall(r'\[DISC\] vb=(\d+) off=(\d+)', t) if int(a) > 1700]
    print('blocos', len(d), d[:60])
