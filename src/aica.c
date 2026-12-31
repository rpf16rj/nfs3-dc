/* SPU do PS1 nos canais do AICA (Dreamcast). Substitui spu.c, que mistura em software e fica só na versão de PC.
 *
 * Os 512 KB da memória de som do PS1 cabem inteiros, já em PCM de 16 bits, na memória do AICA: cada bloco de 16 bytes
 * (28 amostras) tem lugar fixo, 56 bytes por bloco. A conversão acontece quando o jogo grava (DMA); tocar uma voz é
 * só apontar um canal. O NFS3 não usa ruído, modulação nem reverb.
 * A música (.MUS) é um anel nessa memória, regravado a cada interrupção do SPU: a interrupção sai da posição real do
 * canal. O som dos filmes (XA) toca em dois canais com um anel próprio. */
#include <kos.h>
#include <string.h>
#include <math.h>
#include <dc/spu.h>
#include <dc/g2bus.h>
#include <dc/sound/sound.h>
#include <dc/sound/aica_comm.h>
#include "rt.h"
#include "spu.h"
#include "plat.h"

#define RAM_SIZE (512 * 1024)
#define BLOCKS (RAM_SIZE / 16)
#define XRING 8192                                /* amostras por canal do anel do XA */
#define CH_XA 24                                  /* canais 0-23: vozes; 24 e 25: XA */

static uint8_t g_sram[RAM_SIZE] __attribute__((aligned(32)));
static int16_t s_hist[BLOCKS][2];                 /* estado do decodificador no fim de cada bloco */
static uint16_t g_reg[0x200];
#define REG(off) g_reg[((off) - 0x1C00) >> 1]
static uint32_t g_xfer, s_pcm, s_xring;
static volatile uint32_t g_kon, g_koff, g_endx;
static volatile int s_irq_flag, s_irq_pending;
static mutex_t s_mx = MUTEX_INITIALIZER;
uint32_t g_st_kon, g_st_sirq, g_st_xaund, g_st_sndus;

typedef struct {
    uint8_t phase, loop, tail;                    /* phase: 0 parada, 1 ataque, 2 queda, 3 sustentação, 4 soltura */
    int32_t env, wait;
    uint32_t start, end, ls;                      /* endereço inicial, fim e laço (amostras) */
    uint32_t pos, last, age;                      /* posição medida, anterior, passos desde o início */
    uint32_t r_pitch, r_vol;
    uint64_t played;                              /* amostras tocadas, 20.12 (fim das vozes sem laço) */
} Voice;
static Voice g_v[24];

static const int32_t FILT[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};

/* ---- registradores do AICA ------------------------------------------------------------------------------------ */
static inline void areg(int ch, int off, uint32_t v)
{
    static int n;
    if (!(n++ & 7)) g2_fifo_wait();
    g2_write_32(0xA0700000u + (uint32_t)ch * 128 + (uint32_t)off, v);
}
static uint8_t s_log[1025];                       /* volume linear -> atenuação em passos de 0,375 dB */

static inline uint32_t fpitch(uint32_t step)      /* 0x1000 = 44100 Hz */
{
    if (step < 16) step = 16;
    int o = 31 - __builtin_clz(step);
    uint32_t f = o >= 10 ? step >> (o - 10) : step << (10 - o);
    return ((uint32_t)(o - 12) & 15) << 11 | (f & 1023);
}
/* esquerda e direita (0..0x7FFF) -> atenuação total + balanço (3 dB por passo) */
static uint32_t volpan(int32_t l, int32_t r)
{
    if (l < 0) l = -l;
    if (r < 0) r = -r;
    int32_t m = l > r ? l : r, k = l > r ? r : l;
    if (m < 24) return 0xFF000000u;
    int a = s_log[m >> 5 > 1023 ? 1023 : m >> 5], d = k < 24 ? 15 : (s_log[k >> 5] - a + 4) >> 3;
    if (d > 15) d = 15;
    if (d < 0) d = 0;
    return (uint32_t)a << 24 | 0xF00 | (l > r ? 0x10 | d : d);
}
static inline void set_vol(int ch, uint32_t vp)
{
    areg(ch, 36, vp & 0xFFFF);
    areg(ch, 40, 0x24 | (vp >> 24) << 8);
}
static void ch_start(int ch, uint32_t addr, uint32_t ls, uint32_t le, int loop, uint32_t pitch, uint32_t vp, int go)
{
    areg(ch, 0, 0x8000);
    areg(ch, 4, addr & 0xFFFF); areg(ch, 8, ls); areg(ch, 12, le);
    areg(ch, 16, 0x1F); areg(ch, 20, 0x1F); areg(ch, 24, pitch);
    set_vol(ch, vp);
    areg(ch, 0, (go ? 0xC000 : 0x4000) | (loop ? 0x200 : 0) | addr >> 16);
}
static inline void ch_stop(int ch) { areg(ch, 0, 0x8000); }

/* ---- ADPCM do PS1 -> PCM --------------------------------------------------------------------------------------- */
uint32_t g_trace_audio_us;
static void decode_range(uint32_t a0, uint32_t len)
{
    uint64_t audio_start = timer_us_gettime64();
    static int16_t out[32 * 28] __attribute__((aligned(32)));
    uint32_t b0 = a0 >> 4, b1 = (a0 + len + 15) >> 4;
    if (b1 > BLOCKS) b1 = BLOCKS;
    int32_t s1 = b0 ? s_hist[b0 - 1][0] : 0, s2 = b0 ? s_hist[b0 - 1][1] : 0;
    for (int i = 0; i < 24; i++) {                /* começo do laço de uma voz tocando: continua do fim dele */
        Voice *v = &g_v[i];
        if (v->phase && v->loop && (v->start >> 4) + v->ls / 28 == b0) {
            uint32_t e = (v->start >> 4) + v->end / 28 - 1;
            s1 = s_hist[e][0]; s2 = s_hist[e][1];
        }
    }
    while (b0 < b1) {
        /* o destino precisa de 32 bytes de alinhamento: 4 blocos = 224 bytes */
        uint32_t n = b1 - b0 < 32 ? b1 - b0 : 32, dst = b0 * 56;
        int16_t *o = out;
        for (uint32_t k = 0; k < n; k++) {
            const uint8_t *p = g_sram + (b0 + k) * 16;
            int shift = p[0] & 15, f = (p[0] >> 4) & 7;
            if (shift > 12) shift = 9;
            if (f > 4) f = 4;
            int32_t f0 = FILT[f][0], f1 = FILT[f][1];
            for (int i = 0; i < 14; i++) {
                uint32_t c = p[2 + i];
                int32_t s = ((int32_t)(int16_t)(c << 12) >> shift) + ((s1 * f0 + s2 * f1 + 32) >> 6);
                if ((int16_t)s != s) s = s > 0 ? 32767 : -32768;
                *o++ = (int16_t)s;
                int32_t t = ((int32_t)(int16_t)((c >> 4) << 12) >> shift) + ((s * f0 + s1 * f1 + 32) >> 6);
                if ((int16_t)t != t) t = t > 0 ? 32767 : -32768;
                *o++ = (int16_t)t;
                s2 = s; s1 = t;
            }
            s_hist[b0 + k][0] = (int16_t)s1; s_hist[b0 + k][1] = (int16_t)s2;
        }
        spu_memload(s_pcm + dst, out, n * 56);
        b0 += n;
    }
    g_trace_audio_us += (uint32_t)(timer_us_gettime64() - audio_start);
}

/* ---- vozes ------------------------------------------------------------------------------------------------------- */
static void irq_check(uint32_t a, uint32_t len)
{
    if (s_irq_flag || (REG(0x1DAA) & 0x8040) != 0x8040) return;
    uint32_t t = ((uint32_t)REG(0x1DA4) * 8) & (RAM_SIZE - 1);
    if (t - a < len) { s_irq_flag = s_irq_pending = 1; g_st_sirq++; }
}
void psx_spu_irq_poll(void) { if (s_irq_pending) { s_irq_pending = 0; raise_irq(9); } }

static int env_steps(Voice *v, int exp_mode, int decrease, int shift, int step, int ticks)
{
    int32_t cycles = 1 << (shift > 11 ? shift - 11 : 0), st = step << (shift < 11 ? 11 - shift : 0);
    if (exp_mode && !decrease && v->env > 0x6000) cycles *= 4;
    int k = 1 + (ticks - 1) / cycles;
    if (exp_mode && decrease) { st = st * v->env / 0x8000; if (k > 4) k = 4; } else if (k > 16) k = 16;
    v->env += st * k;
    if (exp_mode && decrease && !st) v->env--;
    if (v->env > 0x7FFF) v->env = 0x7FFF;
    if (v->env < 0) v->env = 0;
    v->wait = cycles - 1;
    return (k - 1) * cycles + 1;
}
static void envelope(Voice *v, int i, int ticks)
{
    uint16_t lo = REG(0x1C00 + i * 16 + 8), hi = REG(0x1C00 + i * 16 + 10);
    while (ticks > 0 && v->phase) {
        if (v->phase == 3 && v->env == 0x7FFF && !(hi & 0x4000)) return;
        if (v->wait >= ticks) { v->wait -= ticks; return; }
        ticks -= v->wait; v->wait = 0;
        switch (v->phase) {
        case 1: ticks -= env_steps(v, lo >> 15, 0, (lo >> 10) & 31, 7 - ((lo >> 8) & 3), ticks);
                if (v->env >= 0x7FFF) { v->phase = 2; v->wait = 0; } break;
        case 2: ticks -= env_steps(v, 1, 1, (lo >> 4) & 15, -8, ticks);
                if (v->env <= ((lo & 15) + 1) * 0x800) { v->phase = 3; v->wait = 0; } break;
        case 3: { int dec = (hi >> 14) & 1, s = (hi >> 6) & 3;
                ticks -= env_steps(v, hi >> 15, dec, (hi >> 8) & 31, dec ? -8 + s : 7 - s, ticks); break; }
        default: ticks -= env_steps(v, (hi >> 5) & 1, 1, hi & 31, -8, ticks);
                if (v->env <= 0) { v->phase = 0; v->env = 0; } break;
        }
    }
}
static inline int32_t volume(uint16_t r) { return (r & 0x8000) ? 0x3FFF : (int16_t)(r << 1); }

static uint32_t voice_vol(int i)
{
    int32_t e = g_v[i].env, ml = volume(REG(0x1D80)), mr = volume(REG(0x1D82));
    if ((REG(0x1DAA) & 0xC000) != 0xC000) e = 0;
    uint32_t b = 0x1C00 + (uint32_t)i * 16;
    return volpan((volume(REG(b)) * e >> 15) * ml >> 15, (volume(REG(b + 2)) * e >> 15) * mr >> 15);
}

static void key_on(int i)
{
    Voice *v = &g_v[i];
    uint32_t b = 0x1C00 + (uint32_t)i * 16, a = ((uint32_t)REG(b + 6) * 8) & (RAM_SIZE - 16);
    uint32_t rep = ((uint32_t)REG(b + 14) * 8) & (RAM_SIZE - 16), q = a, n = 0;
    uint8_t f = 0;
    for (; n < 2340 && q < RAM_SIZE; q += 16) { f = g_sram[q + 1]; n++; if (f & 4) rep = q; if (f & 1) break; }
    g_endx &= ~(1u << i);
    v->start = a; v->end = n * 28; v->loop = (f & 3) == 3;
    v->ls = v->loop && rep >= a && rep <= q ? (rep - a) / 16 * 28 : 0;
    v->pos = v->last = 0; v->age = 0; v->played = 0; v->wait = 0; v->env = 0; v->phase = 1;
    if (v->end == 28 && !v->loop) { v->phase = 0; g_endx |= 1u << i; ch_stop(i); return; }   /* bloco mudo da libspu */
    envelope(v, i, 64);
    v->r_pitch = REG(b + 4) > 0x3FFF ? 0x3FFF : REG(b + 4);
    v->r_vol = voice_vol(i);
    ch_start(i, s_pcm + (a >> 4) * 56, v->ls, v->end, v->loop, fpitch(v->r_pitch), v->r_vol, 1);
    irq_check(a, 16);
    g_st_kon++;
}

/* ---- XA ---------------------------------------------------------------------------------------------------------- */
static volatile uint32_t x_w, x_r;                /* amostras gravadas e tocadas */
int g_xa_force;                                   /* filme nativo: volume cheio */
static int x_on; static uint32_t x_pitch = 3511, x_last, x_vp[2], x_age;

static void xa_tick(void)
{
    if (!x_on) {
        if (x_w - x_r < 4032) return;
        uint32_t p = x_r & (XRING - 1);           /* o anel recomeça na amostra 0 */
        if (p) { x_w = x_r = 0; return; }
        for (int c = 0; c < 2; c++) ch_start(CH_XA + c, s_xring + c * XRING * 2, 0, XRING, 1, fpitch(x_pitch), 0xFF000000u, 0);
        x_vp[0] = x_vp[1] = 0xFF000000u;
        areg(CH_XA, 0, g2_read_32(0xA0700000u + CH_XA * 128) | 0xC000);
        x_on = 1; x_last = 0; x_age = 0;
        return;
    }
    if (++x_age > 3) {
        uint32_t p = snd_get_pos(CH_XA);
        x_r += (p - x_last) & (XRING - 1); x_last = p;
        if ((int32_t)(x_w - x_r) < 500) {         /* secou: para e espera encher de novo */
            ch_stop(CH_XA); ch_stop(CH_XA + 1); x_on = 0; x_w = x_r = 0; g_st_xaund++;
            return;
        }
    }
    int on = (REG(0x1DAA) & 0xC001) == 0xC001;
    for (int c = 0; c < 2; c++) {
        int32_t l = g_xa_force ? 0x3FFF : on ? (int16_t)REG(0x1DB0 + c * 2) : 0;
        uint32_t vp = volpan(c ? 0 : l, c ? l : 0);
        if (vp != x_vp[c]) set_vol(CH_XA + c, x_vp[c] = vp);
    }
}

/* ---- passo do som: a cada ~5 ms ------------------------------------------------------------------------------- */
static void tick(int us)
{
    int ticks = us * 441 / 10000;
    uint32_t kon = g_kon, koff = g_koff;
    g_kon &= ~kon; g_koff &= ~koff;
    for (int i = 0; i < 24; i++) {
        Voice *v = &g_v[i];
        if (kon >> i & 1) { key_on(i); continue; }
        if (koff >> i & 1 && v->phase) { v->phase = 4; v->wait = 0; }
        if (!v->phase) continue;
        envelope(v, i, ticks);
        v->played += (uint64_t)ticks * v->r_pitch;
        if (++v->age > 1) {
            uint32_t p = snd_get_pos((unsigned)i);
            if (p < v->end) {
                v->last = v->pos; v->pos = p;
                /* trecho andado desde o passo anterior: endereço da interrupção e fim do laço */
                if (p >= v->last) irq_check(v->start + v->last / 28 * 16, (p / 28 - v->last / 28 + 1) * 16);
                else if (v->loop) {
                    irq_check(v->start + v->last / 28 * 16, (v->end / 28 - v->last / 28) * 16);
                    irq_check(v->start + v->ls / 28 * 16, (p / 28 - v->ls / 28 + 1) * 16);
                    g_endx |= 1u << i;
                }
            }
#ifdef DC_FIM_ANTIGO                              /* defeito da beta 1, com o chip imitando o console (KYONB fica ligado) */
            if (0)
#else
            /* O fim vem da duração, não do chip: snd_is_playing lê KYONB, que no AICA real continua ligado depois que o som
             * acaba (o Flycast o apaga). O jogo só sai da tela RACE quando o ronco do motor termina. */
            if (!v->loop && (v->played >> 12) > v->end + 441)
#endif
            { v->phase = 0; v->env = 0; g_endx |= 1u << i; }
        }
        if (!v->phase) { ch_stop(i); continue; }
        uint32_t p = REG(0x1C00 + i * 16 + 4), vp = voice_vol(i);
        if (p > 0x3FFF) p = 0x3FFF;
        if (p != v->r_pitch) areg(i, 24, fpitch(v->r_pitch = p));
        if (vp != v->r_vol) set_vol(i, v->r_vol = vp);
    }
    xa_tick();
}
static void *snd_thread(void *a)
{
    (void)a;
    uint64_t last = timer_us_gettime64();
    for (;;) {
        thd_sleep(5);
        uint64_t t = timer_us_gettime64();
        int us = (int)(t - last); last = t;
        mutex_lock(&s_mx);
        tick(us > 200000 ? 200000 : us);
        mutex_unlock(&s_mx);
        g_st_sndus += (uint32_t)(timer_us_gettime64() - t);
    }
    return 0;
}

void psx_spu_init(void)
{
    snd_init();
    s_pcm = snd_mem_malloc(BLOCKS * 56);
    s_xring = snd_mem_malloc(XRING * 4);
    if (!s_pcm || !s_xring) fatal(0, "sem memoria de som");
    spu_memset(s_pcm, 0, BLOCKS * 56);
    for (int i = 0; i <= 1024; i++) {
        float d = i ? -20.0f * log10f((float)i / 1023.0f) / 0.375f : 255.0f;
        s_log[i] = d < 0 ? 0 : d > 255 ? 255 : (uint8_t)(d + 0.5f);
    }
    kthread_attr_t at = {.create_detached = 1, .stack_size = 32768, .prio = PRIO_DEFAULT - 1, .label = "som"};
    thd_create_ex(&at, snd_thread, 0);
}

/* ---- registradores do SPU ---------------------------------------------------------------------------------------- */
uint32_t psx_spu_read16(uint32_t off)
{
    off &= ~1u;
    if (off >= 0x1C00 && off < 0x1D80 && (off & 15) == 12) return (uint32_t)g_v[(off - 0x1C00) >> 4].env;
    switch (off) {
    case 0x1D9C: return g_endx & 0xFFFF;
    case 0x1D9E: return g_endx >> 16;
    case 0x1DAE: return (REG(0x1DAA) & 0x3F) | (s_irq_flag ? 0x40 : 0);
    case 0x1DB8: return REG(0x1D80);
    case 0x1DBA: return REG(0x1D82);
    }
    return REG(off);
}
static void key(uint32_t bits, int on)            /* vale o último pedido de cada voz */
{
    int o = irq_disable();
    if (on) { g_koff &= ~bits; g_kon |= bits; } else { g_kon &= ~bits; g_koff |= bits; }
    irq_restore(o);
}
void psx_spu_write16(uint32_t off, uint32_t v)
{
    off &= ~1u; v &= 0xFFFF;
    if (off >= 0x1C00 && off < 0x2000) REG(off) = (uint16_t)v;
    switch (off) {
    case 0x1D88: key(v, 1); break;
    case 0x1D8A: key((v & 0xFF) << 16, 1); break;
    case 0x1D8C: key(v, 0); break;
    case 0x1D8E: key((v & 0xFF) << 16, 0); break;
    case 0x1DA6: g_xfer = v * 8; break;
    case 0x1DAA: if (!(v & 0x40)) s_irq_flag = 0; break;
    case 0x1DA8: {
        uint32_t a = g_xfer & (RAM_SIZE - 2);
        g_sram[a] = (uint8_t)v; g_sram[a + 1] = (uint8_t)(v >> 8);
        if ((a & 15) == 14) { mutex_lock(&s_mx); decode_range(a & ~15u, 16); mutex_unlock(&s_mx); }
        g_xfer += 2;
        break; }
    }
}
void psx_spu_dma(uint32_t madr, uint32_t words, int to_spu)
{
    uint32_t n = words * 4, a = g_xfer & (RAM_SIZE - 1);
    madr &= PSX_RAM_SIZE - 1;
    if (a + n > RAM_SIZE) n = RAM_SIZE - a;
    if (madr + n > PSX_RAM_SIZE) n = PSX_RAM_SIZE - madr;
    if (to_spu) {
        mutex_lock(&s_mx);
        memcpy(g_sram + a, g_ram + madr, n);
        decode_range(a & ~15u, n + (a & 15));
        mutex_unlock(&s_mx);
    } else memcpy(g_ram + madr, g_sram + a, n);
    irq_check(a, n);
    g_xfer += words * 4;
}

/* ---- setor de XA-ADPCM do filme -> anel ---------------------------------------------------------------------------- */
static int32_t g_xh[2][2];
void psx_spu_xa_sector(const uint8_t *sec)
{
    static int16_t tmp[2][18 * 8 * 28] __attribute__((aligned(32)));
    uint8_t coding = sec[19];
    int stereo = coding & 1, units = (coding & 0x10) ? 4 : 8, n[2] = {0, 0};
    x_pitch = (coding >> 2) & 1 ? 1755 : 3511;    /* 18900 ou 37800 Hz */
    for (int g = 0; g < 18; g++) {
        const uint8_t *grp = sec + 24 + g * 128;
        for (int u = 0; u < units; u++) {
            int shift = grp[4 + u] & 15, f = (grp[4 + u] >> 4) & 3, ch = stereo ? (u & 1) : 0;
            if (shift > 12) shift = 9;
            int32_t s1 = g_xh[ch][0], s2 = g_xh[ch][1], f0 = FILT[f][0], f1 = FILT[f][1];
            int16_t *d = tmp[ch] + n[ch];
            const uint8_t *q = grp + 16 + (units == 4 ? u : u >> 1);
            for (int j = 0; j < 28; j++, q += 4) {
                int32_t t = units == 4 ? (int32_t)(int8_t)*q << 8 : (int32_t)(int16_t)((*q >> ((u & 1) * 4)) << 12);
                int32_t s = (t >> shift) + ((s1 * f0 + s2 * f1 + 32) >> 6);
                if ((int16_t)s != s) s = s > 0 ? 32767 : -32768;
                s2 = s1; s1 = s; d[j] = (int16_t)s;
            }
            g_xh[ch][0] = s1; g_xh[ch][1] = s2; n[ch] += 28;
        }
    }
    mutex_lock(&s_mx);
    uint32_t cnt = (uint32_t)n[0];
    if (x_w - x_r + cnt <= XRING - 256) {
        for (int c = 0; c < 2; c++) {
            const int16_t *s = tmp[stereo ? c : 0];
            uint32_t p = x_w & (XRING - 1), m = XRING - p < cnt ? XRING - p : cnt;
            spu_memload(s_xring + c * XRING * 2 + p * 2, (void *)s, m * 2);
            if (m < cnt) spu_memload(s_xring + c * XRING * 2, (void *)(s + m), (cnt - m) * 2);
        }
        x_w += cnt;
    } else g_st_xaund += 1000;                    /* cheio: descarta */
    mutex_unlock(&s_mx);
}
