/* Versão de PC, só para diagnóstico: tempo virtual, rasterizador em software, quadros em PPM e estatísticas.
 * uso: nfs3host <NFS3.PAK> <pasta de saída> <vblanks> [foto a cada N] [input.txt fica no diretório atual] */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../rt.h"
#include "../gpu.h"
#include "../raster.h"
#include "../plat.h"
#include "../pgxp.h"
#include "../savedata.h"

static FILE *g_pakf;
static const char *g_out;
static int g_max_vb, g_every = 60;
void game_main(void);

/* tempo virtual: cada consulta anda um pouco, igual em todas as execuções */
static uint64_t g_t = 1000000;
static int g_step = 25;
static void novas(void);
uint64_t now_us(void) { novas(); return g_t += g_step; }

void logf_(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); }
void fatal(PsxCpu *c, const char *f, ...)
{
    va_list a; va_start(a, f); printf("FATAL: "); vprintf(f, a); va_end(a); printf("\n");
    if (c) for (int i = 0; i < 32; i++) printf("r%d=%08x%c", i, c->r[i], (i & 7) == 7 ? '\n' : ' ');
    for (int i = 0; i < 24; i++) printf(" %08x", g_trace[(g_trace_pos - 1 - i) & (TRACE_SIZE - 1)]);
    printf("\n"); fflush(stdout); exit(1);
}
int plat_pak_open(const char *n) { (void)n; return g_pakf ? 0 : -1; }
/* RDUS = tempo de cada bloco de 64 KB fora do cache (12 blocos, como no Dreamcast): imita um leitor lento */
static uint32_t g_bno[12], g_buse[12], g_bn;
int plat_pak_read(uint32_t off, void *d, uint32_t n)
{
    static int us = -1; if (us < 0) { us = getenv("RDUS") ? atoi(getenv("RDUS")) : 0; memset(g_bno, 255, sizeof g_bno); }
    if (getenv("RDLOG")) printf("ler vb %u setor %u\n", g_vblank_count, off / 2048);
    if (us) for (uint32_t b = off >> 16; b <= (off + n - 1) >> 16; b++) {
        int i, o = 0; for (i = 0; i < 12 && g_bno[i] != b; i++) if (g_buse[i] < g_buse[o]) o = i;
        if (i == 12) { i = o; g_bno[i] = b; g_t += us; }
        g_buse[i] = ++g_bn;
    }
    fseek(g_pakf, off, SEEK_SET); size_t r = fread(d, 1, n, g_pakf); memset((char *)d + r, 0, n - r); return r > 0;
}
void plat_pad_init(void) {}
int plat_pad_present(int p) { return p == 0; }
void plat_pad_read(int port, uint8_t *lo, uint8_t *hi, uint8_t *lx, uint8_t *ly) { *lo = *hi = 0; *lx = *ly = 0x80; }
void plat_rumble(int s, int l) { (void)s; (void)l; }
void plat_audio_init(void) {}
int savedata_present(void) { return 1; }
int savedata_load(uint8_t *c) { FILE *f = getenv("CARD") ? fopen("../card.bin", "rb") : 0; if (!f) return 0; fread(c, 1, 131072, f); fclose(f); return 1; }
void savedata_written(void) { printf("card written vb %u\n", g_vblank_count); }
void savedata_tick(const uint8_t *c) { static int n; if (getenv("CARDW") && ++n % 600 == 0) { FILE *f = fopen("../card.bin", "wb"); fwrite(c, 1, 131072, f); fclose(f); }
    if (getenv("LASTFN")) { printf("vb %u:", g_vblank_count); for (int i = 1; i < 12; i++) printf(" %08x", g_trace[(g_trace_pos - i) & (TRACE_SIZE - 1)]); printf("\n"); } }

/* ---- estatísticas por quadro: paletas, páginas e janelas distintas */
static uint32_t s_clut[4096], s_pc[4096], s_tw[4096]; static int nclut, npc, ntw;
static int add(uint32_t *t, int *n, uint32_t k) { for (int i = 0; i < *n; i++) if (t[i] == k) return 0; if (*n < 4096) t[(*n)++] = k; return 1; }
static uint32_t s_n[16], s_op[256], s_flips, s_prims; static int s_other;
static int m_clut, m_pc, m_tw, m_prims;
static void frame_end(void)
{
    if (nclut > m_clut) m_clut = nclut; if (npc > m_pc) m_pc = npc; if (ntw > m_tw) m_tw = ntw; if ((int)s_prims > m_prims) m_prims = s_prims;
    nclut = npc = ntw = 0; s_prims = 0; s_flips++;
}
uint32_t s_br[9], s_out;
static void note(const uint32_t *w, int rect)
{
    uint32_t op = w[0] >> 24; s_op[op]++; s_prims++;
    int dx, dy, dw, dh; gpu_display(&dx, &dy, &dw, &dh);
    if (g_rs.mask_check) s_n[1]++; if (g_rs.mask_set) s_n[2]++;
    if (g_rs.clip_y0 >= 480 || g_rs.clip_x0 >= 400) s_other++;
    if (!(op & 4)) { s_n[3]++; return; }
    uint32_t page, clut;
    if (rect) { clut = w[2] >> 16; page = g_rs.texpage; }
    else { clut = w[2] >> 16; page = w[(op & 0x10) ? 5 : 4] >> 16; }
    int depth = (page >> 7) & 3; s_n[4 + depth]++;
    if (!(op & 1)) { static uint32_t hb[8]; int k = rect ? 1 : (op & 8) ? 4 : 3, st = 2 + ((op & 0x10) ? 1 : 0), mx = 0;
        for (int i = 0; i < ((op & 0x10) ? k : 1); i++) { uint32_t cc = w[i * st]; for (int b = 0; b < 24; b += 8) { int q = (cc >> b) & 255; if (q > mx) mx = q; } }
        extern uint32_t s_br[9]; s_br[mx <= 128 ? 0 : (mx - 1) / 32]++; }
    { extern uint32_t s_out; int x0=dx,y0=dy; if (g_rs.clip_x0 == dx && g_rs.clip_y0 == dy) s_out++; }
    if (op & 2) s_n[8 + ((page >> 5) & 3)]++;
    uint32_t tw = (uint32_t)(g_rs.tw_mask_x | g_rs.tw_mask_y << 5 | g_rs.tw_off_x << 10 | g_rs.tw_off_y << 15);
    if (depth < 2) { add(s_clut, &nclut, clut | (uint32_t)depth << 16); add(s_pc, &npc, clut | (page & 0x19F) << 16); }
    if (tw) { add(s_tw, &ntw, tw ^ (page & 0x19F) << 20 ^ clut * 2654435761u); s_n[12]++; }
}
#ifdef WATCH
uint32_t g_watch_v;
void watch_hit(uint32_t a)
{
    uint32_t v = *(uint32_t *)(g_ram + WATCH);
    printf("WATCH vb %u %08x -> %08x antes de %08x irq %d; ultimas:", g_vblank_count, g_watch_v, v, a, rt_in_irq());
    for (int i = 1; i < 14; i++) printf(" %08x", g_trace[(g_trace_pos - i) & (TRACE_SIZE - 1)]);
    printf("\n"); g_watch_v = v;
}
#endif
void rdr_init(void) {}
/* quantos polígonos 3D reencontram os vértices precisos (pgxp.c) e quanto a profundidade varia dentro deles */
static uint32_t pg_n[5], pg_r[6], pg_box;
void rdr_poly(const uint32_t *w)
{
    note(w, 0); raster_polygon(w);
    uint32_t op = w[0] >> 24, k[4]; int n = (op & 8) ? 4 : 3, st = 1 + ((op & 4) != 0) + ((op & 0x10) != 0); float z[4] = {0}; const PgEnt *pe[4];
    for (int i = 0; i < n; i++) k[i] = w[1 + i * st];
    if (n == 4 && (k[0] >> 16) == (k[1] >> 16) && (k[2] >> 16) == (k[3] >> 16) && (int16_t)k[0] == (int16_t)k[2]) { pg_box++; return; }
    int h = pg_poly(k, n, pe); for (int i = 0; i < n; i++) if (pe[i]) z[i] = pe[i]->w; pg_n[h == n ? 4 : h]++;
    if (h != n && getenv("PGM")) { static int q; if (g_vblank_count > (uint32_t)atoi(getenv("PGM")) && q++ < 60) printf("PGM vb %u op %02x acha %d/%d: %08x %08x %08x %08x\n", g_vblank_count, op, h, n, k[0], k[1], k[2], n == 4 ? k[3] : 0); }
    if (h == n) { float lo = z[0], hi = z[0]; for (int i = 1; i < n; i++) { if (z[i] < lo) lo = z[i]; if (z[i] > hi) hi = z[i]; } float r = hi / lo; pg_r[r < 1.05f ? 0 : r < 1.2f ? 1 : r < 1.5f ? 2 : r < 2.5f ? 3 : r < 6 ? 4 : 5]++; }
}
void rdr_rect(const uint32_t *w) { note(w, 1); raster_rect(w); }
void rdr_line(int a, int b, uint32_t c, int d, int e, uint32_t f, int s) { s_op[0x40]++; raster_line(a, b, c, d, e, f, s); }
static void ev(const char *k, int x, int y, int w, int h) { static int n; if (getenv("EV") && g_vblank_count >= (uint32_t)atoi(getenv("EV")) && n++ < 400) printf("ev %s vb %u %d,%d %dx%d\n", k, g_vblank_count, x, y, w, h); }
int rdr_fill(int x, int y, int w, int h, uint16_t c) { (void)c; ev("fill", x, y, w, h); return 0; }
void rdr_written(int x, int y, int w, int h) { ev("write", x, y, w, h); }
void rdr_readback(int x, int y, int w, int h) { ev("readback", x, y, w, h); }
void rdr_copy(int sx, int sy, int dx, int dy, int w, int h)
{
    ev("copy", sx, sy, w, h); ev("  to", dx, dy, w, h);
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++)
        g_vram[((dy + j) & 511) * 1024 + ((dx + i) & 1023)] = g_vram[((sy + j) & 511) * 1024 + ((sx + i) & 1023)];
}
void rdr_flip(void) { int x, y, w, h; gpu_display(&x, &y, &w, &h); ev("flip", x, y, w, h); frame_end(); }
void rdr_list_done(void) { pg_list_done(); ev("list", (int)s_prims, g_rs.clip_x0, g_rs.clip_y0, 0); }
static void ppm(const char *name, int x, int y, int w, int h, int rgb24)
{
    char p[300]; snprintf(p, sizeof p, "%s/%s.ppm", g_out, name);
    FILE *f = fopen(p, "wb"); if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
        const uint16_t *r = g_vram + ((y + j) & 511) * 1024; uint8_t c[3];
        if (rgb24) { const uint8_t *b = (const uint8_t *)(r + x) + i * 3; c[0] = b[0]; c[1] = b[1]; c[2] = b[2]; }
        else { uint16_t v = r[(x + i) & 1023]; c[0] = (v & 31) << 3; c[1] = ((v >> 5) & 31) << 3; c[2] = ((v >> 10) & 31) << 3; }
        fwrite(c, 1, 3, f);
    }
    fclose(f);
}
void rdr_vblank(int x, int y, int w, int h, int off, int rgb24)
{
    static int16_t buf[2 * 512];
    if (getenv("UNL")) *(uint16_t *)(g_ram + 0x125F10) |= 0x1FF8;
    psx_spu_mix(buf, 368); psx_spu_mix_xa(buf, 368);
    if (g_vblank_count % 300 == 0) {
        printf("[vb %u] flips %u max/quadro: prims %d cluts %d clut+pag %d janelas %d | 4b %u 8b %u 15b %u flat %u maskchk %u maskset %u semi %u/%u/%u/%u tw %u fora %d disp %d,%d %dx%d%s%s\n",
               g_vblank_count, s_flips, m_prims, m_clut, m_pc, m_tw, s_n[4], s_n[5], s_n[6], s_n[3], s_n[1], s_n[2], s_n[8], s_n[9], s_n[10], s_n[11], s_n[12], s_other,
               x, y, w, h, off ? " off" : "", rgb24 ? " 24bit" : "");
        printf("  brilho<=128:%u 160:%u 192:%u 224:%u 255:%u | na tela visivel %u\n", s_br[0], s_br[4], s_br[5], s_br[6], s_br[7], s_out); memset(s_br, 0, sizeof s_br); s_out = 0;
        printf("  pgxp: painel %u, inteiros %u, parciais %u/%u/%u, nada %u | variação %u %u %u %u %u %u\n", pg_box, pg_n[4], pg_n[1], pg_n[2], pg_n[3], pg_n[0], pg_r[0], pg_r[1], pg_r[2], pg_r[3], pg_r[4], pg_r[5]); memset(pg_n, 0, sizeof pg_n); memset(pg_r, 0, sizeof pg_r); pg_box = 0;
        printf("  ops:"); for (int i = 0; i < 256; i++) if (s_op[i]) printf(" %02x:%u", i, s_op[i]); printf("\n");
        memset(s_n, 0, sizeof s_n); memset(s_op, 0, sizeof s_op); m_clut = m_pc = m_tw = m_prims = s_other = 0; s_flips = 0;
        fflush(stdout);
    }
    if (g_vblank_count % g_every == 0) { char n[32]; snprintf(n, sizeof n, "f%05u", g_vblank_count); if (!off) ppm(n, x, y, w, h, rgb24);
        if (getenv("RAM")) { char q[300]; snprintf(q, sizeof q, "%s/%s.bin", g_out, n); FILE *f = fopen(q, "wb"); fwrite(g_ram, 1, 0x200000, f); fclose(f); } }
    if ((int)g_vblank_count >= g_max_vb) { for (int k = 0; k < 7; k++) printf("dma%d %08x %08x %08x\n", k, io_r32(0x1F801080 + k*16), io_r32(0x1F801084 + k*16), io_r32(0x1F801088 + k*16)); printf("dpcr %08x ptr %08x\n", io_r32(0x1F8010F0), mem_r32(0x80110000u - 12828)); ppm("vram", 0, 0, 1024, 512, 0); { char q[300]; snprintf(q, sizeof q, "%s/ram.bin", g_out); FILE *f = fopen(q, "wb"); fwrite(g_ram, 1, 0x200000, f); fclose(f); } exit(0); }
}
/* NOVAS=a:b  funções vistas pela primeira vez entre os vblanks a e b, com o vblank (o que uma tela começa a fazer) */
static void novas(void)
{
    static int a = -1, b; static uint8_t seen[0x80000]; static uint32_t pos;
    if (a < 0) { a = b = 0; if (getenv("NOVAS")) sscanf(getenv("NOVAS"), "%d:%d", &a, &b); }
    if (!b) return;
    for (; pos != g_trace_pos; pos++) { uint32_t f = g_trace[pos & (TRACE_SIZE - 1)], k = (f & 0x1FFFFF) >> 2;
        if (!seen[k]) { seen[k] = 1; if ((int)g_vblank_count >= a && (int)g_vblank_count <= b) printf("nova vb %u %08x\n", g_vblank_count, f); } }
}
int main(int c, char **v)
{
    if (c < 4) return 2;
    if (getenv("STEP")) g_step = atoi(getenv("STEP"));
    g_pakf = fopen(v[1], "rb"); g_out = v[2]; g_max_vb = atoi(v[3]); if (c > 4) g_every = atoi(v[4]);
    game_main();
}
