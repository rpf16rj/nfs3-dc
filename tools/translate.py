"""Traduz de novo o jogo (work/disc/files -> work/generated), com os alvos de switch que o perfil deixa de fora."""
import pathlib, sys
R = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(R / 'upstream/src'))
from nfs3psp import profiles, __main__ as M
E = {0x80050038, 0x80050128, 0x8005047c, 0x80050ac8}      # estados do carro (8004FB7C): corpo partido em pedaços
for p in profiles.PROFILES.values():
    if 'resident' in p.extra_starts or p.exe_lba: pass
u = profiles.PROFILES['us']
object.__setattr__(u, 'extra_starts', {**u.extra_starts, 'resident': set(u.extra_starts.get('resident', ())) | E})
sys.argv = ['nfs3psp', 'recomp', '--files', str(R / 'work/disc/files'), '--out', sys.argv[1] if len(sys.argv) > 1 else str(R / 'work/generated')]
import os; os.chdir(R / 'upstream')                   # data/memprof
M.main()
