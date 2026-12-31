# Gera as versões Dreamcast dos arquivos do runtime do nfs3-psp-recomp que só precisam de troca de plataforma.
# uso: python -X utf8 tools/adapt.py   (upstream/runtime -> src/)   roda uma vez; depois src/ é editado à mão
import re, sys, pathlib
R = pathlib.Path(__file__).resolve().parent.parent
U, S = R/'upstream/runtime', R/'src'
def rd(p): return p.read_text(encoding='utf8')
def cut(t, a, b, new='', inc=False):
    i = t.index(a); j = t.index(b, i + len(a))
    return t[:i] + new + t[j + (len(b) if inc else 0):]
def sub(t, a, b, n=1):
    assert t.count(a) >= 1, a[:80]
    return t.replace(a, b) if n == 0 else t.replace(a, b, n)
def common(t):
    t = re.sub(r'#include <psp\w+\.h>\n', '', t)
    t = re.sub(r'#include "(me|ge)\.h"\n', '', t)
    t = re.sub(r'ME_UC\((\w+(?:\[\w+\])?)\)', r'\1', t)
    return t
out = {}
for f in ('rt.h','sio.h','card.h','spu.h','cdrom.h','mdec.h','mdec.c','cardfs.c','bios.c'):
    out[f] = common(rd(U/'src'/f))
out['nfs3rt.h'] = rd(U/'include/nfs3rt.h'); out['gte_fast.h'] = rd(U/'include/gte_fast.h')
out['gte.c'] = common(rd(U/'src/gte.c'))
# ---- core.c
t = common(rd(U/'src/core.c'))
t = sub(t, '__asm__(".globl g_ram\\n.set g_ram, g_ram_mem + 0x8000");',
 '#ifdef __sh__\n__asm__(".globl _g_ram\\n.set _g_ram, _g_ram_mem + 0x8000");\n#else\n__asm__(".globl g_ram\\n.set g_ram, g_ram_mem + 0x8000");\n#endif')
t = cut(t, 'uint64_t now_us(void)\n', '/* Stack for interrupt handlers')
t = cut(t, '/* Real CPU clock:', 'void rt_poll(PsxCpu *c)')
t = cut(t, '    extern volatile int g_quit;', '    g_poll_budget = POLL_INTERVAL;')
t = cut(t, '        /* The log writer (priority', '        {\n            extern uint32_t g_timer_ticks[3]', '        if (!g_rt_report) goto no_report;\n')
t = cut(t, '        g_cpu_mhz = measure_mhz();', '        extern uint32_t g_ot_entries')
t = sub(t, '            logf_("trace distinct:%s\\n", line);\n        }\n', '            logf_("trace distinct:%s\\n", line);\n        }\nno_report:;\n')
t = cut(t, '    {\n        extern void ge_poll_async(void);', '    PT_(1);')
t = cut(t, '        /* Under PSPLink (started', '    }\n    PT_(2);')
t = sub(t, 'uint64_t g_poll_now; ', 'int g_rt_report = 1;\nuint64_t g_poll_now; ')
out['core.c'] = t
# ---- io.c
t = common(rd(U/'src/io.c'))
t = cut(t, 'int g_bench_stage;', 'static int g_walk_pending;', 'void gpu_walk(uint32_t madr);   /* gpu.c */\n')
t = cut(t, 'static int g_walk_pending;', 'static void dma_run(int ch)')
t = cut(t, '            /* Asynchronous lists only in races', '            uint64_t t0 = now_us();')
t = cut(t, '            if ((g_gebench &&', '            gpu_walk(madr);')
t = cut(t, '            if (g_me_active) { if (me_post_block', '            if (chcr & 1) {')
t = cut(t, '        if (g_walk_pending && g_walk_madr', '        for (uint32_t i = 0; i < n; i++) {\n            *(uint32_t *)(g_ram + a) = (i')
t = sub(t, '    if (ch == 2) g_walk_pending = 0;\n', '')
t = sub(t, 'g_me_active ? me_gpu_read() : gpu_read()', 'gpu_read()')
t = sub(t, '(g_me_active ? me_gpu_status() : gpu_status())', 'gpu_status()')
t = sub(t, '        if (g_me_active && (v & 0x01000000u)) me_note_wait();\n', '')
t = sub(t, 'if (g_me_active) me_post_gp0(v); else ', ''); t = sub(t, 'if (g_me_active) me_post_gp1(v); else ', '')
out['io.c'] = t
# ---- sio.c
t = common(rd(U/'src/sio.c'))
t = cut(t, '    sceCtrlSetSamplingCycle(0);', '    load_inject();', '    plat_pad_init();\n')
t = cut(t, '    SceCtrlData d;', '    for (int i = 0; i < g_ninject; i++)', '''    uint8_t lo = 0, hi = 0;
    plat_pad_read(&lo, &hi, &g_lx, &g_ly);
''')
t = sub(t, '#include "game.h"\n', '#include "game.h"\n#include "plat.h"\n')
out['sio.c'] = t
# ---- cdrom.c
t = common(rd(U/'src/cdrom.c'))
t = sub(t, '#include "game.h"\n', '#include "game.h"\n#include "plat.h"\n')
t = cut(t, 'static SceUID g_pak = -1;', 'static PakRun *g_runs;', 'static int g_pak = -1;\n')
t = cut(t, '/* Read-ahead cache over', 'static uint8_t g_index;')
t = cut(t, '    char path[320];', '    if (g_cd_legacy) {')
t = cut(t, '    g_cache = memalign', '    struct { char magic[8]', '    g_pak = plat_pak_open(NFS3_PAK_NAME);\n')
t = sub(t, 'sceIoRead(g_pak, &h, sizeof h) != sizeof h', '!plat_pak_read(0, &h, sizeof h)')
t = sub(t, 'logf_("no data pack (%s)\\n", path);\n        if (g_pak >= 0) sceIoClose(g_pak);', 'logf_("no data pack\\n");')
t = sub(t, 'sceIoRead(g_pak, g_runs, sizeof(PakRun) * g_nruns);', 'plat_pak_read(sizeof h, g_runs, sizeof(PakRun) * g_nruns);')
t = sub(t, 'logf_("data pack %s: %u runs, %u sectors\\n", path, ', 'logf_("data pack: %u runs, %u sectors\\n", ')
t = cut(t, '    g_pf_fd = sceIoOpen', 'static uint32_t g_xa_all', '''}

static int pak_read(uint32_t off, uint8_t *dst, uint32_t n) { return plat_pak_read(off, dst, n); }

''')
t = cut(t, '    logf_("cd: %u synchronous pack reads', '    if (g_xa_all) logf_(')
t = sub(t, '    g_pf_sync = g_pf_waits = 0;\n', '')
out['cdrom.c'] = t
# ---- card.c
t = common(rd(U/'src/card.c'))
t = cut(t, '/* IMPORT.MCD next to', 'void card_init(void)')
t = sub(t, '    if (card_import(have)) return;\n', '')
t = t.replace('PSP save data', 'VMU')
out['card.c'] = t; out['savedata.h'] = rd(U/'src/savedata.h')
for f in ('raster.c','raster.h'): out[f] = common(rd(U/'src'/f))
out['raster.h'] = cut(out['raster.h'], '/* The drawing state lives', 'void raster_state_init', 'extern RasterState g_rs;\n')
S.mkdir(exist_ok=True)
for k, v in out.items():
    (S/k).write_text(v, encoding='utf8', newline='\n')
    left = sorted(set(re.findall(r'\b(sce\w+|me_\w+|ge_\w+|PSP_\w+|g_me_\w+|SceUID)\b', v)))
    print(k, len(v), left)
