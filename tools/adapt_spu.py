import pathlib,re
R = pathlib.Path(__file__).resolve().parent.parent
t = (R/'upstream/runtime/src/spu.c').read_text(encoding='utf8')
t = re.sub(r'#include <psp\w+\.h>\n', '', t)
t = t.replace('#include "spu.h"\n', '#include "spu.h"\n#include "plat.h"\n', 1)
i = t.index('/* CD-XA music at 44.1 kHz'); j = t.index('static void mix_xa'); t = t[:i] + t[j:]
t = t.replace('static void mix_xa(int16_t *out, int n)', 'void spu_mix_xa(int16_t *out, int n)').replace('static void mix_spu(int16_t *out, int n)', 'void spu_mix(int16_t *out, int n)')
i = t.index('#define SPU_BLOCK'); j = t.index('/* ---- registers ---')
t = t[:i] + '''void spu_init(void)
{
    memset(g_reg, 0, sizeof g_reg);
    g_xa_step = (uint32_t)(0x10000ull * 37800 / 44100);
    plat_audio_init();
}

''' + t[j:]
(R/'src/spu.c').write_text(t, encoding='utf8', newline='\n')
