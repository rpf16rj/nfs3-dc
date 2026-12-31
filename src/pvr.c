/* Renderer: polígonos do PS1 direto no PowerVR2.
 *
 * A lista ordenada do PowerVR recebe a geometria de uma vez, na ordem das primitivas do jogo. A profundidade serve
 * à interpolação de textura, sem recortes intermediários. O caminho original de três listas continua disponível
 * em compilações de comparação.
 *
 * Texturas: blocos da VRAM (potência de 2), por página, paleta e ganho. Um byte da VRAM do PS1 (2 texels de 4 bits ou
 * 1 de 8) serve direto como índice VQ do PVR, com a paleta já combinada no codebook: 4 bits por texel e quase nenhuma
 * conversão. O bloco VQ tem 2x2 texels, então a altura (e a largura, em 8 bits) sai repetida. Blocos pequenos, em que
 * o codebook de 2 KB não compensa, viram ARGB1555 twiddled. O PS1
 * multiplica o texel por até 2 (cor 0x80 = 1); o PVR só vai até 1, então o ganho (1, 1,5 ou 2) entra na textura. */
#include <kos.h>
#include <dc/biosfont.h>
#include <string.h>
#include <stdlib.h>
#include "rt.h"
#include "gpu.h"
#include "raster.h"
#include "plat.h"
#include "pgxp.h"

#define SCR_W 640
#define SCR_H 480

typedef struct { uint32_t flags; float x, y, z, u, v; uint32_t argb, oargb; } Vert;

/* ---- lista em RAM ------------------------------------------------------------------------------------------- */
#define LIST_MAX (6 * 1024)                       /* blocos de 32 bytes por lista */
/* dois conjuntos de listas: um em montagem e a última cena cheia ("base"), reenviada por baixo de caixas de aviso */
static Vert s_ptb[2][LIST_MAX] __attribute__((aligned(32))), s_trb[2][LIST_MAX] __attribute__((aligned(32)));
static int s_bank;
#define s_pt s_ptb[s_bank]
#define s_tr s_trb[s_bank]
static struct { int ok, bg, held, op, pt, tr, ordered; uint32_t frame; float zmax; } s_base;
static int n_pt, n_tr;
static int s_open, s_ordered;
/* O HUD identifica a corrida no fluxo de listas. A pausa mantém a última
   cena. Menus, filmes e telas de carga usam as listas convencionais. */
static uint32_t s_last_hud_frame;
static int s_pause;
static uint32_t s_frame = 1;                      /* número da cena */
uint32_t g_st_prims[3], g_st_conv, g_st_convb, g_st_evict, g_st_scenes, g_st_wait_us, g_st_drop;

/* ---- geometria da tela -------------------------------------------------------------------------------------- */
static int s_w = 320, s_h = 240;                  /* tamanho do quadro do jogo */
static float s_sx = 2.0f, s_sy = 2.0f;
static int s_ox, s_oy;                            /* canto do buffer onde o jogo desenha agora */
static int s_clipped;                             /* a área de desenho é menor que o buffer */

/* buffers com imagem escrita pela CPU (telas de carga, filmes) */
typedef struct { int x, y; int dirty; int black; uint32_t seen; } Buf;
static Buf s_buf[4];
static int n_buf;

static Buf *buf_get(int x, int y)
{
    for (int i = 0; i < n_buf; i++) if (s_buf[i].x == x && s_buf[i].y == y) return &s_buf[i];
    static int nx;
    Buf *b = n_buf < 4 ? &s_buf[n_buf++] : &s_buf[nx++ & 3];
    b->x = x; b->y = y; b->dirty = 0; b->black = 0;
    return b;
}

/* ---- VRAM: geração por bloco de 64x32 ----------------------------------------------------------------------- */
static uint32_t s_gen[16][16], s_wcount = 1;

static uint32_t area_gen(int x, int y, int w, int h)
{
    uint32_t g = 0;
    for (int by = y >> 5; by <= (y + h - 1) >> 5; by++)
        for (int bx = x >> 6; bx <= (x + w - 1) >> 6; bx++) {
            uint32_t v = s_gen[by & 15][bx & 15];
            if (v > g) g = v;
        }
    return g;
}

/* ---- texturas ------------------------------------------------------------------------------------------------ */
#define TEX_MAX 1536
#define HASH 2048
enum { VAR_ALL, VAR_OPAQUE, VAR_SEMI };           /* que texels entram: todos, só STP=0, só STP=1 */
enum { TF_HOLES = 1, TF_OPAQUE = 2, TF_SEMI = 4 };
typedef struct Tex {
    uint32_t k1, k2;
    struct Tex *next, *older, *newer;             /* lista de uso: s_lru.newer é a mais antiga */
    pvr_ptr_t mem;
    uint32_t used, checked, gen;
    uint16_t bytes32;
    uint16_t h; uint8_t flags, lw, lh, vq;
    uint32_t hdr2, hdr3;                          /* tamanho e formato/endereço prontos */
} Tex;
static Tex s_tex[TEX_MAX];
static Tex *s_hash[HASH], s_lru, *s_freet;
static uint16_t s_tw[256];                        /* espalha os bits: twiddle */
static uint16_t s_conv[256 * 256] __attribute__((aligned(32)));

static uint8_t s_lg[513];                         /* posição do bit mais alto: o SH-4 não tem instrução para isso */
static inline int ilog2(int v) { return v > 512 ? 10 : s_lg[v]; }
static inline uint16_t swap_rb(uint16_t c) { return (uint16_t)(0x8000 | ((c & 31) << 10) | (c & 0x3E0) | ((c >> 10) & 31)); }
static uint16_t gain_tab[3][32];

static inline uint16_t conv_texel(uint16_t c, int gain, int var, uint8_t *fl)
{
    if (!c) { *fl |= TF_HOLES; return 0; }
    *fl |= (c & 0x8000) ? TF_SEMI : TF_OPAQUE;
    if (var == VAR_OPAQUE && (c & 0x8000)) return 0;
    if (var == VAR_SEMI && !(c & 0x8000)) return 0;
    const uint16_t *g = gain_tab[gain];
    return (uint16_t)(0x8000 | (g[c & 31] << 10) | (g[(c >> 5) & 31] << 5) | g[(c >> 10) & 31]);
}

static inline void lru_out(Tex *t) { t->older->newer = t->newer; t->newer->older = t->older; }
static inline void lru_in(Tex *t) { t->older = s_lru.older; t->newer = &s_lru; s_lru.older->newer = t; s_lru.older = t; }
static inline void touch(Tex *t) { if (t->used != s_frame) { t->used = s_frame; lru_out(t); lru_in(t); } }
static inline uint32_t hash_of(uint32_t k1, uint32_t k2) { return (k1 * 2654435761u ^ k2 * 2246822519u) >> 21; }

/* ---- memória de textura ---------------------------------------------------------------------------------------
 * O pvr_mem_* do KOS guarda as contas dele dentro da própria VRAM, e pvr_mem_available percorre todos os blocos livres.
 * Ler a VRAM pelo SH-4 é muito lento no console (o Flycast não mostra): com a memória cheia, cada textura nova custava
 * milhares dessas leituras. Aqui um bloco só é pedido ao KOS e as contas ficam na RAM principal. */
uint32_t g_st_vmreads, g_st_vmcalls;              /* medição: leituras da VRAM que o alocador do KOS faz ao consultar */
#ifdef DC_VRAM_KOS
#include <malloc.h>
extern struct mallinfo pvr_int_mallinfo(void);
uint32_t vm_available(void)
{
    struct mallinfo mi = pvr_int_mallinfo();
    g_st_vmreads += 2 * (uint32_t)mi.ordblks; g_st_vmcalls++;
    return pvr_mem_available();
}
static pvr_ptr_t vm_malloc(uint32_t n) { return pvr_mem_malloc(n); }
static void vm_release(pvr_ptr_t p) { pvr_mem_free(p); }
static void vm_init(void) {}
#else
#define VM_UNIT 256
#define VM_BLKS (2 * TEX_MAX + 64)
typedef struct { uint16_t off, n, prev, next, fp, fn, free; } VmBlk;      /* unidades; 0 = nenhum */
static VmBlk s_vb[VM_BLKS];
static uint16_t s_vmap[8 * 1024 * 1024 / VM_UNIT], s_vbin[32], s_vspare;  /* começo do bloco -> descritor */
static uint8_t *s_vbase;
static uint32_t s_vfree;
static inline int vm_bin(uint32_t n) { int k = 31 - __builtin_clz(n); return k ? k * 2 + (int)(n >> (k - 1) & 1) : 0; }
static void vm_link(int i)
{
    VmBlk *b = &s_vb[i]; int k = vm_bin(b->n);
    b->free = 1; b->fp = 0; b->fn = s_vbin[k];
    if (b->fn) s_vb[b->fn].fp = (uint16_t)i;
    s_vbin[k] = (uint16_t)i;
}
static void vm_unlink(int i)
{
    VmBlk *b = &s_vb[i];
    if (b->fp) s_vb[b->fp].fn = b->fn; else s_vbin[vm_bin(b->n)] = b->fn;
    if (b->fn) s_vb[b->fn].fp = b->fp;
    b->free = 0;
}
uint32_t vm_available(void) { return s_vfree * VM_UNIT; }
static pvr_ptr_t vm_malloc(uint32_t bytes)
{
    uint32_t n = (bytes + VM_UNIT - 1) / VM_UNIT;
    int best = 0;
    if (!n) n = 1;
    for (int k = vm_bin(n); k < 32 && !best; k++)     /* o que sobra menos, na primeira faixa de tamanho que serve */
        for (int i = s_vbin[k]; i; i = s_vb[i].fn)
            if (s_vb[i].n >= n && (!best || s_vb[i].n < s_vb[best].n)) { best = i; if (s_vb[i].n == n) break; }
    if (!best) return 0;
    VmBlk *b = &s_vb[best];
    vm_unlink(best);
    if (b->n > n && s_vspare) {                   /* o resto continua livre */
        int j = s_vspare; VmBlk *r = &s_vb[j];
        s_vspare = r->fn;
        r->off = (uint16_t)(b->off + n); r->n = (uint16_t)(b->n - n);
        r->prev = (uint16_t)best; r->next = b->next;
        if (b->next) s_vb[b->next].prev = (uint16_t)j;
        b->next = (uint16_t)j; b->n = (uint16_t)n;
        vm_link(j);
    }
    s_vfree -= b->n; s_vmap[b->off] = (uint16_t)best;
    return (pvr_ptr_t)(s_vbase + (uint32_t)b->off * VM_UNIT);
}
static void vm_drop(int i) { s_vb[i].fn = s_vspare; s_vspare = (uint16_t)i; }
static void vm_release(pvr_ptr_t p)
{
    int i = s_vmap[((uint8_t *)p - s_vbase) / VM_UNIT]; VmBlk *b = &s_vb[i];
    s_vfree += b->n;
    int j = b->next;
    if (j && s_vb[j].free) {
        vm_unlink(j); b->n += s_vb[j].n; b->next = s_vb[j].next;
        if (b->next) s_vb[b->next].prev = (uint16_t)i;
        vm_drop(j);
    }
    j = b->prev;
    if (j && s_vb[j].free) {
        vm_unlink(j); s_vb[j].n += b->n; s_vb[j].next = b->next;
        if (b->next) s_vb[b->next].prev = (uint16_t)j;
        vm_drop(i); i = j;
    }
    vm_link(i);
}
static void vm_init(void)
{
    uint32_t n = ((uint32_t)pvr_mem_available() - 16384) & ~4095u;
    while (!(s_vbase = (uint8_t *)pvr_mem_malloc(n))) n -= 4096;
    for (int i = VM_BLKS - 1; i > 1; i--) vm_drop(i);
    s_vb[1] = (VmBlk){.off = 0, .n = (uint16_t)(n / VM_UNIT)};
    s_vfree = n / VM_UNIT;
    vm_link(1);
}
#endif

/* libera a textura menos usada; nunca as das duas últimas cenas (ainda podem estar sendo lidas) */
static int evict(void)
{
    Tex *b = s_lru.newer;
    if (b == &s_lru || b->used + 2 >= (s_base.held ? s_base.frame : s_frame)) return 0;
    Tex **pp = &s_hash[b->h];
    while (*pp && *pp != b) pp = &(*pp)->next;
    if (*pp) *pp = b->next;
    lru_out(b);
    vm_release(b->mem);
    b->next = s_freet; s_freet = b;
    g_st_evict++;
    return 1;
}
static pvr_ptr_t vram_alloc(uint32_t n)
{
    pvr_ptr_t m;
    for (;;) {
#ifdef DC_VRAM_KOS
        if (vm_available() > n + 65536 && (m = vm_malloc(n))) return m;
        if (!evict()) return vm_available() > n + 8192 ? vm_malloc(n) : 0;
#else
        if ((m = vm_malloc(n)) || !evict()) return m;
#endif
    }
}

/* VQ: índices = bytes crus da VRAM do PS1; bw x h bytes a partir do byte ub da linha v0 da página */
static void convert_vq(Tex *t, int tpx, int tpy, int depth, int clx, int cly, int u0, int v0, int bw, int h, int gain, int var)
{
    static uint32_t cb[512] __attribute__((aligned(32)));
    static uint16_t ix[32768] __attribute__((aligned(32)));
    uint16_t pal[256];
    uint8_t pf[256], fl = 0;
    static uint8_t seen[256];
    static uint16_t tx[256];
    int n = depth ? 256 : 16;
    const uint16_t *cl = g_vram + cly * 1024;
    for (int i = 0; i < n; i++) { pf[i] = 0; pal[i] = conv_texel(cl[(clx + i) & 1023], gain, var, &pf[i]); }
    if (depth) for (int i = 0; i < 256; i++) { uint32_t c = pal[i] | (uint32_t)pal[i] << 16; cb[i * 2] = cb[i * 2 + 1] = c; }
    else for (int i = 0; i < 256; i++) {          /* coluna esquerda = nibble baixo, direita = alto */
        uint32_t l = pal[i & 15], q = pal[i >> 4];
        cb[i * 2] = l | l << 16; cb[i * 2 + 1] = q | q << 16;
    }
    int m = bw < h ? bw : h, ls = ilog2(m), ub = depth ? u0 : u0 >> 1;
    uint8_t any = 0, all = 0xFF;
    for (int i = 0; i < n; i++) { any |= pf[i]; all &= pf[i]; }
    int same = any == all;                        /* paleta toda do mesmo tipo: não é preciso saber quais cores aparecem */
    if (same) fl = any; else memset(seen, 0, sizeof seen);
    for (int x = 0; x < bw; x++) tx[x] = (uint16_t)(s_tw[x & (m - 1)] + (bw > h ? (uint32_t)(x >> ls) << (2 * ls) >> 1 : 0));
    for (int y = 0; y < h; y += 2) {
        const uint8_t *a = (const uint8_t *)(g_vram + ((tpy + v0 + y) & 511) * 1024 + tpx) + ub, *b = a + 2048;
        uint16_t *o = ix + ((uint32_t)s_tw[(y & (m - 1)) >> 1] << 1) + (h > bw ? (uint32_t)(y >> ls) << (2 * ls) >> 1 : 0);
        if (same) for (int x = 0; x < bw; x += 2) {
            uint32_t p = *(const uint16_t *)(a + x), q = *(const uint16_t *)(b + x);
            o[tx[x]] = (uint16_t)((p & 0xFF) | q << 8); o[tx[x + 1]] = (uint16_t)(p >> 8 | (q & 0xFF00));
        }
        else for (int x = 0; x < bw; x++) {
            uint32_t p = a[x], q = b[x];
            seen[p] = 1; seen[q] = 1;
            o[tx[x]] = (uint16_t)(p | q << 8);
        }
    }
    if (same) {}
    else if (depth) { for (int i = 0; i < 256; i++) if (seen[i]) fl |= pf[i]; }
    else for (int i = 0; i < 256; i++) if (seen[i]) fl |= pf[i & 15] | pf[i >> 4];
    t->flags = fl;
    sq_cpy(t->mem, cb, 2048);
    sq_cpy((uint8_t *)t->mem + 2048, ix, (size_t)((bw * h + 31) & ~31));
    g_st_conv++; g_st_convb += 2048 + (uint32_t)bw * h;
}

/* converte o bloco (u0,v0,w,h) da página; mask/off: janela de textura que não é um retângulo simples */
static void convert(Tex *t, int tpx, int tpy, int depth, int clx, int cly, int u0, int v0, int w, int h, int gain, int var,
                    int mu, int ou, int mv, int ov)
{
    uint16_t pal[256];
    uint8_t pf[256], fl = 0;
    int n = depth == 0 ? 16 : depth == 1 ? 256 : 0;
    for (int i = 0; i < n; i++) {
        pf[i] = 0;
        pal[i] = conv_texel(g_vram[cly * 1024 + ((clx + i) & 1023)], gain, var, &pf[i]);
    }
    int m = w < h ? w : h, ls = m == w ? t->lw : t->lh;
    for (int y = 0; y < h; y++) {
        int v = ((v0 + y) & mv) | ov;
        const uint16_t *row = g_vram + ((tpy + v) & 511) * 1024;
        uint32_t ty = s_tw[y & (m - 1)], tb = h > w ? (uint32_t)(y >> ls) << (2 * ls) : 0;
        for (int x = 0; x < w; x++) {
            int u = ((u0 + x) & mu) | ou;
            uint16_t c;
            if (depth == 0) { int i = (row[(tpx + (u >> 2)) & 1023] >> ((u & 3) * 4)) & 15; c = pal[i]; fl |= pf[i]; }
            else if (depth == 1) { int i = (row[(tpx + (u >> 1)) & 1023] >> ((u & 1) * 8)) & 255; c = pal[i]; fl |= pf[i]; }
            else c = conv_texel(row[(tpx + u) & 1023], gain, var, &fl);
            uint32_t idx = ((uint32_t)s_tw[x & (m - 1)] << 1 | ty) + (w > h ? (uint32_t)(x >> ls) << (2 * ls) : tb);
            s_conv[idx] = c;
        }
    }
    t->flags = fl;
    pvr_txr_load(s_conv, t->mem, (uint32_t)w * h * 2);
    g_st_conv++;
    g_st_convb += (uint32_t)w * h * 2;
}


uint32_t g_tc_new, g_tc_stale, g_tc_us;            /* medição: texturas novas, refeitas porque a VRAM mudou, tempo */
static Tex *tex_get(uint32_t page, uint32_t clut, int u0, int v0, int lw, int lh, int gain, int var, uint32_t tw)
{
    uint32_t k1 = (page & 0x1F) | ((page >> 7) & 3) << 5 | clut << 7 | (uint32_t)gain << 23 | (uint32_t)var << 25;
    uint32_t k2 = (uint32_t)u0 >> 3 | (uint32_t)v0 >> 3 << 5 | (uint32_t)lw << 10 | (uint32_t)lh << 14 | (tw ? (tw * 0x9E3779B1u) & 0xFFFC0000u : 0);
    uint32_t h = hash_of(k1, k2);
    Tex *t = s_hash[h];
    while (t && (t->k1 != k1 || t->k2 != k2)) t = t->next;
    int depth = (page >> 7) & 3, tpx = (page & 15) * 64, tpy = ((page >> 4) & 1) * 256;
    if (depth == 3) depth = 2;
    int clx = (clut & 0x3F) * 16, cly = (clut >> 6) & 0x1FF, w = 1 << lw, ht = 1 << lh;
    if (t && t->checked == s_wcount) { touch(t); return t; }
    int mu = 255, ou = 0, mv = 255, ov = 0, ax = tpx + (u0 >> (2 - depth)), aw = w >> (2 - depth), ay = tpy + v0, ah = ht;
    if (tw) {                                     /* janela irregular: a página inteira pela fórmula */
        mu = 255 & ~((tw & 31) * 8); mv = 255 & ~(((tw >> 5) & 31) * 8);
        ou = (((tw >> 10) & tw) & 31) * 8; ov = (((tw >> 15) & (tw >> 5)) & 31) * 8;
        ax = tpx; aw = 256 >> (2 - depth); ay = tpy; ah = 256;
    }
    uint32_t gen = area_gen(ax, ay, aw < 1 ? 1 : aw, ah);
    if (depth < 2) { uint32_t g2 = area_gen(clx, cly, depth ? 256 : 16, 1); if (g2 > gen) gen = g2; }
    if (t) {
        if (t->gen >= gen) { t->checked = s_wcount; touch(t); return t; }
        if (t->used + 2 >= (s_base.held ? s_base.frame : s_frame)) { /* não alterar a cena congelada */
            t->k1 = 0xFFFFFFFFu;                  /* some da busca, liberada pelo LRU */
            t = 0;
        }
    }
    /* VQ: 4 bits em blocos >= 64x32 texels; 8 bits >= 64x64 */
    int bw = depth == 0 ? w / 2 : w;
    /* O conversor VQ lê bytes contíguos. Páginas que cruzam o limite
       horizontal da VRAM precisam do conversor que aplica o wrap. */
    int vq = depth < 2 && !tw && ax + aw <= 1024 && bw >= 8 &&
        (depth ? w * ht >= 4096 : w * ht >= 2048);
    uint64_t tc0 = timer_us_gettime64();
    if (t) g_tc_stale++; else g_tc_new++;
    if (!t) {
        if (!s_freet && !evict()) return 0;
        pvr_ptr_t m = vram_alloc(vq ? 2048 + (uint32_t)bw * ht : (uint32_t)w * ht * 2);
        if (!m || !s_freet) { if (m) vm_release(m); return 0; }
        t = s_freet; s_freet = t->next;
        t->mem = m; t->k1 = k1; t->k2 = k2; t->lw = (uint8_t)lw; t->lh = (uint8_t)lh; t->h = (uint16_t)h; t->vq = (uint8_t)vq;
        t->next = s_hash[h]; s_hash[h] = t;
        t->used = s_frame; lru_in(t);
        t->hdr2 = vq ? (uint32_t)(lw + depth - 3) << 3 | (uint32_t)(lh + 1 - 3) : (uint32_t)(lw - 3) << 3 | (uint32_t)(lh - 3);
        t->hdr3 = (PVR_TXRFMT_ARGB1555 | PVR_TXRFMT_TWIDDLED) | (vq ? PVR_TXRFMT_VQ_ENABLE : 0) | (((uint32_t)m & 0x00FFFFF8) >> 3);
    }
    if (vq) convert_vq(t, tpx, tpy, depth, clx, cly, u0, v0, bw, ht, gain, var);
    else convert(t, tpx, tpy, depth, clx, cly, u0, v0, w, ht, gain, var, mu, ou, mv, ov);
    g_tc_us += (uint32_t)(timer_us_gettime64() - tc0);
    t->gen = gen; t->checked = s_wcount; touch(t);
    return t;
}

/* ---- envio --------------------------------------------------------------------------------------------------- */
enum { L_OP, L_PT, L_TR };
#define OP_BATCH 256
#ifdef DC_PVR_ORDERED
#define OP_MAX (12 * 1024)                        /* duas câmeras podem dividir a mesma lista */
#else
#define OP_MAX 7168
#endif
static Vert s_opb[2][OP_MAX] __attribute__((aligned(32)));
#define s_op s_opb[s_bank]
static int n_op, s_op_sent, s_op_wrap;            /* wrap: a cena não coube e não serve de base */
static uint32_t s_lh[3][4];                       /* último cabeçalho de cada lista */
static void op_flush(void) { if (n_op > s_op_sent) { sq_cpy((void *)PVR_TA_INPUT, s_op + s_op_sent, (size_t)(n_op - s_op_sent) * 32); s_op_sent = n_op; } }
static inline Vert *alloc_blocks(int list, int n)
{
    if (s_ordered) {
        if (n_op + n > OP_MAX) { s_op_wrap = 1; g_st_drop++; return 0; }
        Vert *v = s_op + n_op; n_op += n;
        return v;
    }
    if (list == L_OP) {
        if (n_op - s_op_sent + n > OP_BATCH) op_flush();
        if (n_op + n > OP_MAX) { op_flush(); n_op = s_op_sent = 0; s_op_wrap = 1; }
        Vert *v = s_op + n_op;
        n_op += n;
        return v;
    }
    int *c = list == L_PT ? &n_pt : &n_tr;
    if (*c + n > LIST_MAX) { g_st_drop++; return 0; }
    Vert *v = (list == L_PT ? s_pt : s_tr) + *c;
    *c += n;
    return v;
}

/* O PS1 não apaga a tela sozinho: caixas de aviso são pintadas sobre o que já estava lá. Uma cena que cobre pouco da
 * tela leva junto a última cena cheia, atrás dela (o quadro pronto fica na área de 32 bits e não serve de textura). */
static uint32_t s_cov;                            /* pixels opacos pedidos desde a última cena */
uint32_t g_st_held;

static void z_reset(void);
static void frame_open(void)
{
    if (s_open) return;
    uint64_t t0 = timer_us_gettime64();
    pvr_wait_ready();
    g_st_wait_us += (uint32_t)(timer_us_gettime64() - t0);
    pvr_scene_begin();
#ifdef DC_PVR_ORDERED
    s_ordered = s_pause && s_base.ok ? s_base.ordered :
        s_last_hud_frame != 0 && s_frame - s_last_hud_frame <= 6 && s_w <= 384;
#endif
    if (!s_ordered) pvr_list_begin(PVR_LIST_OP_POLY);
    s_open = 1; n_pt = n_tr = n_op = s_op_sent = s_op_wrap = 0; z_reset();
    s_lh[0][0] = s_lh[1][0] = s_lh[2][0] = 0;
}

static uint32_t s_cmd[3], s_m1[3], s_m2_tex[3], s_m2_flat[3];
static uint32_t s_ord_cmd, s_ord_m1, s_ord_tex, s_ord_flat;
static void flush_list(int list, Vert *v, int n);
/* fatores de mistura por modo semitransparente do PS1: média, soma, subtração (aproximada por B*(1-F)), soma/4 */
static const uint32_t s_blend[4] = {
    (uint32_t)PVR_BLEND_SRCALPHA << 29 | (uint32_t)PVR_BLEND_INVSRCALPHA << 26,
    (uint32_t)PVR_BLEND_ONE << 29 | (uint32_t)PVR_BLEND_ONE << 26,
    (uint32_t)PVR_BLEND_ZERO << 29 | (uint32_t)PVR_BLEND_INVDESTCOLOR << 26,
    (uint32_t)PVR_BLEND_ONE << 29 | (uint32_t)PVR_BLEND_ONE << 26,
};
int g_filter;                                     /* 1 = bilinear na primitiva atual */
int g_smooth;                                     /* menu inicial: bilinear no 3D (painel e menus ficam sem filtro) */

/* cabeçalho (só quando muda) e espaço para n vértices */
static inline Vert *put_open(int list, const Tex *t, int repeat, int semi, int n)
{
    int hwlist = s_ordered ? L_TR : list;
    uint32_t h0 = (s_ordered ? s_ord_cmd : s_cmd[hwlist]) | (t ? 8 : 0);
    uint32_t h1 = (s_ordered ? s_ord_m1 : s_m1[hwlist]) | (t ? 1u << 25 : 0), h2, h3;
    if (t) {
        h2 = (s_ordered ? s_ord_tex : s_m2_tex[hwlist]) | t->hdr2 |
            (repeat ? 0 : 3u << 15) | (g_filter ? 1u << 13 : 0);
        h3 = t->hdr3;
    } else { h2 = s_ordered ? s_ord_flat : s_m2_flat[hwlist]; h3 = 0; }
    if (s_ordered) {
        int blend = list == L_TR ? semi : 0;
        uint32_t factors = s_blend[blend];
        if (blend == 1 || blend == 3)
            factors = (uint32_t)PVR_BLEND_SRCALPHA << 29 | (uint32_t)PVR_BLEND_ONE << 26;
        h2 = (h2 & 0x03ffffffu) | factors;
    } else if (list == L_TR) h2 = (h2 & 0x03ffffffu) | s_blend[semi];
    uint32_t *l = s_lh[hwlist];
    int hd = l[0] != h0 || l[2] != h2 || l[3] != h3;
    Vert *d = alloc_blocks(list, n + hd);
    if (!d) return 0;
    if (hd) {
        uint32_t *h = (uint32_t *)d++;
        h[0] = l[0] = h0; h[1] = h1; h[2] = l[2] = h2; h[3] = l[3] = h3;
        h[4] = h[5] = h[6] = h[7] = 0;
    }
    g_st_prims[list]++;
    return d;
}
static void put(int list, const Tex *t, int repeat, int semi, int n, const Vert *src)
{
    Vert *d = put_open(list, t, repeat, semi, n);
    if (!d) return;
    const uint32_t *s = (const uint32_t *)src;
    uint32_t *o = (uint32_t *)d;
    for (int i = 0; i < n; i++, o += 8, s += 8) {
        o[0] = i == n - 1 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
        o[1] = s[1]; o[2] = s[2]; o[3] = s[3]; o[4] = s[4]; o[5] = s[5]; o[6] = s[6]; o[7] = 0;
    }
}

static inline int sx11(uint32_t v) { return ((int32_t)(v << 21)) >> 21; }

/* recorte pelo retângulo de desenho (tela dividida): polígono convexo -> leque em tiras */
static void clip_put(int list, const Tex *t, int repeat, int semi, int n, const Vert *v)
{
    float cx0 = (g_rs.clip_x0 - s_ox) * s_sx, cx1 = (g_rs.clip_x1 + 1 - s_ox) * s_sx;
    float cy0 = (g_rs.clip_y0 - s_oy) * s_sy, cy1 = (g_rs.clip_y1 + 1 - s_oy) * s_sy;
    int in = 1;
    for (int i = 0; i < n; i++) if (v[i].x < cx0 || v[i].x > cx1 || v[i].y < cy0 || v[i].y > cy1) { in = 0; break; }
    if (in) { put(list, t, repeat, semi, n, v); return; }
    for (int tri = 0; tri < n - 2; tri++) {
        Vert a[10], b[10];
        int na = 3;
        for (int i = 0; i < 3; i++) a[i] = v[tri + i];
        for (int e = 0; e < 4 && na; e++) {
            int nb = 0;
            for (int i = 0; i < na; i++) {
                const Vert *p = &a[i], *q = &a[(i + 1) % na];
                float dp = e == 0 ? p->x - cx0 : e == 1 ? cx1 - p->x : e == 2 ? p->y - cy0 : cy1 - p->y;
                float dq = e == 0 ? q->x - cx0 : e == 1 ? cx1 - q->x : e == 2 ? q->y - cy0 : cy1 - q->y;
                if (dp >= 0) b[nb++] = *p;
                if ((dp >= 0) != (dq >= 0)) {
                    float k = dp / (dp - dq);
                    Vert *r = &b[nb++];
                    *r = *p;
                    r->x += (q->x - p->x) * k; r->y += (q->y - p->y) * k;
                    if (p->z == q->z) { r->u += (q->u - p->u) * k; r->v += (q->v - p->v) * k; }
                    else {                        /* u, v lineares só depois de multiplicados por z */
                        float z = p->z + (q->z - p->z) * k, a = p->z * (1.0f - k) / z, b = q->z * k / z;
                        r->z = z; r->u = p->u * a + q->u * b; r->v = p->v * a + q->v * b;
                    }
                    uint32_t c = 0;
                    for (int s = 0; s < 32; s += 8) {
                        int cp = (p->argb >> s) & 255, cq = (q->argb >> s) & 255;
                        c |= (uint32_t)(cp + (int)((cq - cp) * k)) << s;
                    }
                    r->argb = c;
                }
            }
            na = nb;
            memcpy(a, b, sizeof(Vert) * (size_t)nb);
        }
        if (na < 3) continue;
        Vert s[10];                               /* leque -> tira: 0 1 n-1 2 n-2 ... */
        int lo = 1, hi = na - 1, k = 0;
        s[k++] = a[0];
        while (lo <= hi) { s[k++] = a[lo++]; if (lo <= hi) s[k++] = a[hi--]; }
        for (int i = 0; i < k; i++) s[i].flags = PVR_CMD_VERTEX;
        put(list, t, repeat, semi, k, s);
    }
}

static inline void emit(int list, const Tex *t, int repeat, int semi, int n, const Vert *v)
{
    if (s_clipped) clip_put(list, t, repeat, semi, n, v); else put(list, t, repeat, semi, n, v);
}

/* vértice de entrada: tela já em pontos do PVR, u,v e cor crus do PS1 */
typedef struct { float x, y; int u, v; uint32_t c; } In;

/* ---- profundidade ---------------------------------------------------------------------------------------------
 * O PS1 pinta na ordem da lista; aqui a ordem vira profundidade: cada polígono fica logo acima do maior z já usado nos
 * quadrados de tela que ele toca. O PVR corrige a perspectiva da textura quando o z dos vértices é proporcional a 1/w, mas a
 * profundidade cresceria pela razão entre o ponto mais perto e o mais longe em cada camada, e estouraria. Então o polígono é
 * cortado em faixas de razão s_band, todas no mesmo intervalo de z (não se cobrem), cada uma com a perspectiva exata.
 * Onde o desvio seria menor que PG_ERR pontos, o z é um só. */
#define ZT 6                                      /* quadrados de 64 pontos */
#define ZTW (SCR_W >> ZT)
#define ZTH ((SCR_H + 63) >> ZT)
#define Z_LIM 65536.0f
#define Z_BASE (1.0f / 1048576.0f)                /* do fundo ao limite cabem 2^36; o emulador perde precisão fora disso */
/* razão da faixa: larga enquanto sobra profundidade (2^0,7, 2^0,4 e 2^0,2) */
#define Z_BANDW(m) ((m) < 1.0f ? 1.624505f : (m) < 4096.0f ? 1.319508f : 1.148698f)
#ifndef PG_ERR
#define PG_ERR 3.0f
#endif
static float s_zt[ZTH][ZTW], s_zmax;
float g_st_zmax;
uint32_t g_st_persp;                              /* polígonos com perspectiva */
static const PgEnt *const *s_pw;                  /* vértices precisos do polígono atual; 0 = sem perspectiva */
static int s_cut;                                 /* o polígono atual vai em faixas: z dos vértices de 1 a hi/lo */
static float s_band, s_zm;                           /* e esta é a base de cada uma */

static int s_zkx, s_zky;                          /* pontos do jogo -> quadrados, 16.16 */
static float s_z1;
static float s_z0 = Z_BASE;                       /* base da cena: mais alta quando o quadro anterior foi levado junto (hold_draw) */
static void z_reset(void) { s_z0 = s_base.held ? 4096.0f : Z_BASE; s_z1 = s_zmax = s_z0; for (int i = 0; i < ZTH * ZTW; i++) s_zt[0][i] = s_z0; }
/* Um canto com profundidade destoante é outro vértice que caiu no mesmo pixel: 1/w é um plano na tela, vale o que dizem os
 * outros três (num quadrilátero que é assim mesmo, a conta devolve o próprio valor). 0 = não deu para saber */
static int w_fix(float *w, float *lo, float *hi)
{
    float h2 = 0, l2 = 1e30f; int a = 0, b = 0;
    for (int i = 1; i < 4; i++) { if (w[i] > w[a]) a = i; if (w[i] < w[b]) b = i; }
    for (int i = 0; i < 4; i++) { if (i != a && w[i] > h2) h2 = w[i]; if (i != b && w[i] < l2) l2 = w[i]; }
    int k = w[a] > 1.8f * h2 ? a : l2 > 1.8f * w[b] ? b : -1;
    if (k < 0) return 1;
    const PgEnt *p = s_pw[k], *q = s_pw[(k + 1) & 3], *r = s_pw[(k + 2) & 3], *s = s_pw[(k + 3) & 3];
    float zq = 1.0f / w[(k + 1) & 3], zr = 1.0f / w[(k + 2) & 3], zs = 1.0f / w[(k + 3) & 3];
    float ax = r->x - q->x, ay = r->y - q->y, bx = s->x - q->x, by = s->y - q->y, px = p->x - q->x, py = p->y - q->y, d = ax * by - ay * bx;
    if (d < 4.0f && d > -4.0f) return 0;
    float z = zq + ((zr - zq) * (px * by - py * bx) + (zs - zq) * (ax * py - ay * px)) / d;
    if (z * w[a] * 8.0f < 1.0f || z * w[b] > 8.0f) return 0;
    w[k] = 1.0f / z;
    *lo = *hi = w[0];
    for (int i = 1; i < 4; i++) { if (w[i] < *lo) *lo = w[i]; if (w[i] > *hi) *hi = w[i]; }
    return 1;
}
static int s_bb[4];                               /* caixa da primitiva atual em pontos do jogo: x0, x1, y0, y1 */
static void z_set(int n, float *z)
{
    if (s_ordered) {
    /* Z só dá ao PVR a razão para interpolar UV. A pintura é na ordem de envio. */
    s_cut = 0;
    if (s_pw) {
        float w[4], lo = s_pw[0]->w, hi = lo;
        for (int i = 0; i < n; i++) {
            w[i] = s_pw[i]->w;
            if (w[i] < lo) lo = w[i];
            if (w[i] > hi) hi = w[i];
        }
        if (lo > 0 && (n != 4 || hi <= 1.8f * lo || w_fix(w, &lo, &hi))) {
            float span_x = (s_bb[1] - s_bb[0]) * s_sx;
            float span_y = (s_bb[3] - s_bb[2]) * s_sy;
            float span = span_x > span_y ? span_x : span_y;
            if (span * (hi - lo) > 2.0f * PG_ERR * (hi + lo)) {
                for (int i = 0; i < n; i++) z[i] = 256.0f / w[i];
                return;
            }
        }
    }
    for (int i = 0; i < n; i++) z[i] = 1.0f;
    return;
    }
    if (!g_pgfix) { s_cut = 0; s_z1 *= 1.0f + 1.0f / 4096.0f; s_zmax = s_z1; for (int i = 0; i < n; i++) z[i] = s_z1; return; }
    int kx = s_zkx, ky = s_zky, a0 = (s_bb[0] * kx) >> 16, a1 = (s_bb[1] * kx) >> 16, b0 = (s_bb[2] * ky) >> 16, b1 = (s_bb[3] * ky) >> 16;
    if (a0 < 0) a0 = 0;
    if (b0 < 0) b0 = 0;
    if (a1 > ZTW - 1) a1 = ZTW - 1;
    if (b1 > ZTH - 1) b1 = ZTH - 1;
    float m = s_z0, top;
    for (int b = b0; b <= b1; b++) for (int a = a0; a <= a1; a++) if (s_zt[b][a] > m) m = s_zt[b][a];
    m *= 1.0f + 1.0f / 4096.0f;
    top = m;
    s_cut = 0;
    if (s_pw) {
        float lo = s_pw[0]->w, hi = lo, lx = (float)(s_bb[1] - s_bb[0]) * s_sx, l = (float)(s_bb[3] - s_bb[2]) * s_sy;
        if (lx > l) l = lx;
        float pw[4] = {lo};
        for (int i = 1; i < n; i++) { float w = pw[i] = s_pw[i]->w; if (w < lo) lo = w; else if (w > hi) hi = w; }
        if (n == 4 && hi > 1.8f * lo && !w_fix(pw, &lo, &hi)) goto flat;
        if (l > 1280.0f) l = 1280.0f;
        if (l * (hi - lo) > 2.0f * PG_ERR * (hi + lo)) {   /* desvio sem perspectiva: L * (r - 1) / 2(r + 1) */
            g_st_persp++;
            if (hi > lo * (s_band = Z_BANDW(m))) {
                s_cut = 1; s_zm = m; top = m * s_band;
                for (int i = 0; i < n; i++) z[i] = hi / pw[i];
            } else {
                float t = m * hi;
                top = t / lo;
                if (top > Z_LIM) { top = m; goto flat; }
                for (int i = 0; i < n; i++) z[i] = t / pw[i];
            }
            if (top > Z_LIM) top = m;             /* cut_ring faz a mesma conta e deixa cada faixa com um z só */
            goto mark;
        }
    }
flat:
    for (int i = 0; i < n; i++) z[i] = m;
mark:
    if (top > s_zmax) s_zmax = top;
    for (int b = b0; b <= b1; b++) for (int a = a0; a <= a1; a++) s_zt[b][a] = top;
}

static inline uint32_t col_mix(uint32_t a, uint32_t b, int k)   /* k: 0 a 256 */
{
    if (a == b) return a;
    uint32_t rb = ((a & 0xFF00FF) * (uint32_t)(256 - k) + (b & 0xFF00FF) * (uint32_t)k) >> 8 & 0xFF00FF;
    return (a & 0xFF000000u) | rb | (((a & 0xFF00) * (uint32_t)(256 - k) + (b & 0xFF00) * (uint32_t)k) >> 8 & 0xFF00);
}
/* aresta: x, y, u*z e v*z são lineares em z (= 1/w) */
typedef struct { const Vert *a, *b; float dx, dy, du, dv, uz, vz, id; } Edge;
static inline void edge_set(Edge *e, const Vert *a, const Vert *b)
{
    float d = b->z - a->z, id = d > 0 ? 1.0f / d : 0;
    e->a = a; e->b = b; e->id = id; e->uz = a->u * a->z; e->vz = a->v * a->z;
    e->dx = (b->x - a->x) * id; e->dy = (b->y - a->y) * id;
    e->du = (b->u * b->z - e->uz) * id; e->dv = (b->v * b->z - e->vz) * id;
}
static inline void edge_pt(Vert *o, const Edge *e, float z, float iz)
{
    float t = z - e->a->z;
    o->x = e->a->x + t * e->dx; o->y = e->a->y + t * e->dy;
    o->u = (e->uz + t * e->du) * iz; o->v = (e->vz + t * e->dv) * iz;
    o->argb = e->a->argb == e->b->argb ? e->a->argb : col_mix(e->a->argb, e->b->argb, (int)(t * e->id * 256.0f));
}
static inline void vset(Vert *o, const Vert *a, float z) { o->x = a->x; o->y = a->y; o->z = z; o->u = a->u; o->v = a->v; o->argb = a->argb; }
static inline int z_seen(int n, const Vert *o)    /* a faixa encosta na tela? */
{
    int l = 1, r = 1, u = 1, d = 1;
    for (int i = 0; i < n; i++) { l &= o[i].x < 0; r &= o[i].x > SCR_W; u &= o[i].y < 0; d &= o[i].y > SCR_H; }
    return !(l | r | u | d);
}
static inline int out_code(const Vert *v) { return (v->x < 0) | (v->x > SCR_W) << 1 | (v->y < 0) << 2 | (v->y > SCR_H) << 3; }
uint32_t g_st_bands;
/* polígono convexo dado pelo contorno: duas correntes de arestas, do vértice mais longe ao mais perto */
static int cut_ring(int list, const Tex *t, int repeat, int semi, int n, const Vert *const *ring)
{
    const Vert *c[2][4], *top;
    int lo = 0, hi = 0, ix[2] = {1, 1}, out = 0;
    for (int i = 0; i < n; i++) {
        const Vert *v = ring[i];
        if (v->z < ring[lo]->z) lo = i;
        if (v->z > ring[hi]->z) hi = i;
        out |= out_code(v);
    }
    top = ring[hi];
    for (int s = 0; s < 2; s++) {
        int i = lo, k = 0;
        for (;;) {
            c[s][k] = ring[i];
            if (k && c[s][k]->z < c[s][k - 1]->z) return 0;
            k++;
            if (i == hi) break;
            if (s) { if (--i < 0) i = n - 1; } else if (++i == n) i = 0;
        }
    }
    const float band = s_band, ib = 1.0f / band;
    const int flat = s_zm * band > Z_LIM;
    const float zm = s_zm, zt = flat ? zm : zm * band;
    float z1 = band, iz = ib;
    while (z1 <= ring[lo]->z) { z1 *= band; iz *= ib; }
    float q = flat ? 0 : zm * iz * band;          /* de profundidade para o z da faixa */
    Vert p[2][5], o[10];
    Edge e[2];
    vset(&p[0][0], ring[lo], flat ? zm : ring[lo]->z * q); p[1][0] = p[0][0];
    edge_set(&e[0], c[0][0], c[0][1]); edge_set(&e[1], c[1][0], c[1][1]);
    for (;;) {
        int k[2], last = z1 >= top->z;
        for (int s = 0; s < 2; s++) {
            int m = 1;
            while (e[s].b != top && e[s].b->z <= z1) {
                const Vert *b = e[s].b;
                vset(&p[s][m++], b, flat ? zm : b->z * q);
                edge_set(&e[s], b, c[s][++ix[s]]);
            }
            if (!last) { edge_pt(&p[s][m], &e[s], z1, iz); p[s][m++].z = zt; }
            k[s] = m;
        }
        int a = k[1] > k[0], m = 0;               /* tira alternando as correntes, a mais comprida primeiro */
        if (last) { vset(&p[!a][k[!a]++], top, flat ? zm : top->z * q); if (k[!a] > k[a]) a = !a; }
        const Vert *A = p[a], *B = p[!a];
        int ka = k[a], kb = k[!a];
        if (!s_clipped && !out) {                 /* direto na lista */
            Vert *d = put_open(list, t, repeat, semi, ka + kb);
            if (d) {
                Vert *z = d + ka + kb - 1;
                for (int i = 0; i < ka; i++) {
                    d->flags = PVR_CMD_VERTEX; d->oargb = 0; vset(d++, &A[i], A[i].z);
                    if (i < kb) { d->flags = PVR_CMD_VERTEX; d->oargb = 0; vset(d++, &B[i], B[i].z); }
                }
                z->flags = PVR_CMD_VERTEX_EOL;
            }
        } else {
            for (int i = 0; i < ka; i++) { vset(&o[m++], &A[i], A[i].z); if (i < kb) vset(&o[m++], &B[i], B[i].z); }
            if (z_seen(m, o)) emit(list, t, repeat, semi, m, o);
        }
        g_st_bands++;
        if (last) return 1;
        if (out) {                                /* o resto do polígono já saiu da tela */
            int oc = out_code(&p[0][k[0] - 1]) & out_code(&p[1][k[1] - 1]) & out_code(top);
            for (int s = 0; s < 2 && oc; s++) for (int i = ix[s]; c[s][i] != top; i++) oc &= out_code(c[s][i]);
            if (oc) return 1;
        }
        for (int s = 0; s < 2; s++) vset(&p[s][0], &p[s][k[s] - 1], zm);
        q = flat ? 0 : zm * iz; z1 *= band; iz *= ib;
    }
}
static void emit_cut(int list, const Tex *t, int repeat, int semi, int n, const Vert *v)
{
    if (n == 4) {
        const Vert *r[4] = {v, v + 1, v + 3, v + 2};
        if (cut_ring(list, t, repeat, semi, 4, r)) return;
    }
    for (int i = 0; i < n - 2; i++) {
        const Vert *r[3] = {v + i, v + i + 1, v + i + 2};
        cut_ring(list, t, repeat, semi, 3, r);
    }
}
static inline void emit3(int list, const Tex *t, int repeat, int semi, int n, const Vert *v)
{
    if (s_cut) emit_cut(list, t, repeat, semi, n, v); else emit(list, t, repeat, semi, n, v);
}

/* cor do vértice: c/128/ganho para texturas, c/255 para cor lisa */
static inline uint32_t vcol(uint32_t c, int gain, uint32_t a)
{
    static const uint16_t mul[4] = {510, 340, 255, 256};   /* 8.8: 2/1, 2/1,5, 2/2, liso */
    uint32_t m = mul[gain], r = ((c & 255) * m) >> 8, g = (((c >> 8) & 255) * m) >> 8, b = (((c >> 16) & 255) * m) >> 8;
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    return a | r << 16 | g << 8 | b;
}

static void set_target(void)
{
    static int lw, lh;
    if (!g_rs.dirty && lw == s_w && lh == s_h) return;
    int lx0 = g_rs.clip_x0, ly0 = g_rs.clip_y0, lx1 = g_rs.clip_x1, ly1 = g_rs.clip_y1;
    lw = s_w; lh = s_h; g_rs.dirty = 0;
    s_zkx = (SCR_W << (16 - ZT)) / s_w; s_zky = (SCR_H << (16 - ZT)) / s_h;
    int bw = s_w > 512 ? 640 : s_w > 384 ? 512 : s_w > 320 ? 368 : s_w > 256 ? 320 : 256;
    s_ox = lx0 / bw * bw;
    s_oy = ly0 >= 256 ? 256 : 0;
    s_clipped = !(lx0 <= s_ox && ly0 <= s_oy && lx1 >= s_ox + s_w - 1 && ly1 >= s_oy + s_h - 1);
}


static void draw(uint32_t op, int n, const In *p, uint32_t page, uint32_t clut)
{
    static Vert v[4];
    if (!s_open) frame_open();
    int semi = (op & 2) != 0, mode = (page >> 5) & 3;
    float z[4];
    z_set(n, z);
    uint32_t alpha = semi && mode == 0 ? 0x80000000u : 0xFF000000u;
    if (!(op & 4)) {
        for (int i = 0; i < n; i++) {
            uint32_t c = p[i].c;
            if (semi && mode == 3) c = (c >> 2) & 0x3F3F3F;
            v[i].argb = alpha | (c & 255) << 16 | (c & 0xFF00) | ((c >> 16) & 255);
            v[i].x = p[i].x; v[i].y = p[i].y; v[i].z = z[i];
        }
        emit(semi ? L_TR : L_OP, 0, 0, mode, n, v);
        return;
    }
    int gain = 0;
    if (!(op & 1)) {
        uint32_t hi = p[0].c | p[1].c | p[2].c | p[n - 1].c;
        if (hi & 0x808080) {
            uint32_t mx = 0;
            for (int i = 0; i < n; i++) {
                uint32_t c = p[i].c, a = c & 255, b = (c >> 8) & 255, d = (c >> 16) & 255;
                if (a > mx) mx = a;
                if (b > mx) mx = b;
                if (d > mx) mx = d;
            }
            gain = mx <= 136 ? 0 : mx <= 200 ? 1 : 2;
        }
    }
    int umin = p[0].u, umax = umin, vmin = p[0].v, vmax = vmin;
    for (int i = 1; i < n; i++) {
        int u = p[i].u, w = p[i].v;
        if (u < umin) umin = u; else if (u > umax) umax = u;
        if (w < vmin) vmin = w; else if (w > vmax) vmax = w;
    }
    int u0, v0, lw, lh, repeat = 0;
    uint32_t tw = 0;
    int mx_ = g_rs.tw_mask_x, my_ = g_rs.tw_mask_y;
    if (mx_ | my_) {
        int ww = 256 - mx_ * 8, wh = 256 - my_ * 8;
        repeat = 1;
        if (!(ww & (ww - 1)) && !(wh & (wh - 1))) {
            u0 = (g_rs.tw_off_x & mx_) * 8; v0 = (g_rs.tw_off_y & my_) * 8;
            lw = ilog2(ww); lh = ilog2(wh);
        } else {
            tw = (uint32_t)(mx_ | my_ << 5 | g_rs.tw_off_x << 10 | g_rs.tw_off_y << 15);
            u0 = v0 = 0; lw = lh = 8;
        }
    } else {
        if (umax > umin) umax--;
        if (vmax > vmin) vmax--;
        lw = umin == umax ? 0 : 1 + s_lg[umin ^ umax];
        lh = vmin == vmax ? 0 : 1 + s_lg[vmin ^ vmax];
        if (lw < 4) lw = 4;
        if (lh < 4) lh = 4;
        if (lw > 8) { lw = 8; repeat = 1; }
        if (lh > 8) { lh = 8; repeat = 1; }
        u0 = umin & ~((1 << lw) - 1) & 255; v0 = vmin & ~((1 << lh) - 1) & 255;
    }
    static const float inv[10] = {1, 1 / 2.f, 1 / 4.f, 1 / 8.f, 1 / 16.f, 1 / 32.f, 1 / 64.f, 1 / 128.f, 1 / 256.f, 1 / 512.f};
    float iu = inv[lw], iv = inv[lh];
    int fu = repeat ? 0 : u0, fv = repeat ? 0 : v0;
    for (int i = 0; i < n; i++) {
        uint32_t c = p[i].c;
        if (op & 1) c = 0xFFFFFFFFu;
        else {
            if (semi && mode == 3) c = (c >> 2) & 0x3F3F3F;
            c = vcol(c, gain, 0xFF000000u);
        }
        v[i].x = p[i].x; v[i].y = p[i].y; v[i].z = z[i];
        v[i].u = (float)(p[i].u - fu) * iu; v[i].v = (float)(p[i].v - fv) * iv;
        v[i].argb = c;
    }
    Tex *t = tex_get(page, clut, u0, v0, lw, lh, gain, VAR_ALL, tw);
    if (!t) { g_st_drop++; return; }
    /* Filtrar entre texels de cobertura diferente abre frestas na lista PT
       e mistura a cor de texels vazios nas superfícies translúcidas. */
    if ((t->flags & TF_HOLES) || semi) g_filter = 0;
    if (!repeat) {
        /* Mantém a amostra dentro do recorte da primitiva no atlas do PS1.
           Os UVs máximos de um intervalo crescente são exclusivos. */
        float edge = g_filter ? 0.5f : 0.0625f;
        float u_lo = (umin - u0 + edge) * iu;
        float u_hi = (umax - u0 + 1.0f - edge) * iu;
        float v_lo = (vmin - v0 + edge) * iv;
        float v_hi = (vmax - v0 + 1.0f - edge) * iv;
        for (int i = 0; i < n; i++) {
            if (v[i].u < u_lo) v[i].u = u_lo;
            if (v[i].u > u_hi) v[i].u = u_hi;
            if (v[i].v < v_lo) v[i].v = v_lo;
            if (v[i].v > v_hi) v[i].v = v_hi;
        }
    }
    if (!semi || !(t->flags & TF_SEMI)) {
        emit3(t->flags & TF_HOLES ? L_PT : L_OP, t, repeat, 0, n, v);
        return;
    }
    if (t->flags & TF_OPAQUE) {                   /* mistura: os texels com STP=0 são opacos */
        Tex *o = tex_get(page, clut, u0, v0, lw, lh, gain, VAR_OPAQUE, tw);
        if (o) emit3(L_PT, o, repeat, 0, n, v);
        t = tex_get(page, clut, u0, v0, lw, lh, gain, VAR_SEMI, tw);
        if (!t) return;
    }
    if (mode == 0) for (int i = 0; i < n; i++) v[i].argb = (v[i].argb & 0xFFFFFF) | alpha;
    emit3(L_TR, t, repeat, mode, n, v);
}

/* A posição subpixel de uma aresta é compartilhada pelos polígonos
   daquela cena, mesmo quando um deles só tem o XY inteiro do pacote. */
#define SCREEN_VERTEX_SLOTS 8192u
typedef struct { uint32_t key, frame; float dx, dy; } ScreenVertex;
static ScreenVertex screen_vertices[SCREEN_VERTEX_SLOTS];

static void correct_position(In *v, int x, int y, int draw_x, int draw_y, const PgEnt *pg)
{
    uint32_t key = (uint16_t)(x + draw_x) | (uint32_t)(uint16_t)(y + draw_y) << 16;
    uint32_t index = ((key ^ key >> 16) * 2654435761u + (key >> 16) * 2246822519u) >> 19;
    for (unsigned probes = 0; probes < SCREEN_VERTEX_SLOTS; probes++) {
        ScreenVertex *entry = &screen_vertices[index];
        if (entry->frame != s_frame) {
            float dx = pg ? pg->x - (float)x : 0.0f;
            float dy = pg ? pg->y - (float)y : 0.0f;
            entry->key = key;
            entry->frame = s_frame;
            entry->dx = dx > -1.05f && dx < 1.05f ? dx : 0.0f;
            entry->dy = dy > -1.05f && dy < 1.05f ? dy : 0.0f;
        }
        if (entry->key == key) {
            v->x += entry->dx * s_sx;
            v->y += entry->dy * s_sy;
            return;
        }
        index = (index + 1) & (SCREEN_VERTEX_SLOTS - 1);
    }
}

void rdr_poly(const uint32_t *w)
{
    uint32_t op = w[0] >> 24, page = g_rs.texpage, clut = 0, col = w[0] & 0xFFFFFF;
    int n = (op & 8) ? 4 : 3;
    In v[4]; uint32_t key[4];
    set_target();
    int minx = 9999, maxx = -9999, miny = 9999, maxy = -9999, dx = g_rs.off_x - s_ox, dy = g_rs.off_y - s_oy;
    float sx = s_sx, sy = s_sy;
    if (op & 4) {                                 /* página e paleta: segunda e primeira coordenadas */
        clut = w[2] >> 16;
        page = ((op & 0x10) ? w[5] : w[4]) >> 16;
        g_rs.texpage = (g_rs.texpage & ~0x9FFu) | (page & 0x9FF);
    }
    w++;
    for (int i = 0; i < n; i++) {
        if (i && (op & 0x10)) col = *w++ & 0xFFFFFF;
        uint32_t xy = *w++; key[i] = xy;
        int x = sx11(xy) + dx, y = sx11(xy >> 16) + dy;
        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
        v[i].x = (float)x * sx; v[i].y = (float)y * sy; v[i].c = col;
        if (op & 4) { uint32_t uv = *w++; v[i].u = uv & 0xFF; v[i].v = (uv >> 8) & 0xFF; }
    }
    if (maxx < 0 || maxy < 0 || minx >= s_w || miny >= s_h || maxx - minx >= 1024 || maxy - miny >= 512) return;
    if (!(op & 2)) s_cov += (uint32_t)(((maxx > s_w ? s_w : maxx) - (minx < 0 ? 0 : minx)) * ((maxy > s_h ? s_h : maxy) - (miny < 0 ? 0 : miny))) >> (n == 3);
    s_bb[0] = minx; s_bb[1] = maxx + 1; s_bb[2] = miny; s_bb[3] = maxy + 1;
    /* quadrado alinhado à tela = painel ou menu */
    int box = n == 4 && ((v[0].y == v[1].y && v[2].y == v[3].y && v[0].x == v[2].x && v[1].x == v[3].x) ||
                         (v[0].x == v[1].x && v[2].x == v[3].x && v[0].y == v[2].y && v[1].y == v[3].y));
    const PgEnt *pg[4];
    extern int g_walk_hud;
    if (g_pgfix && (!box || (op & 4))) {
        int hit = pg_poly(key, n, pg);
        if (hit == n && (op & 4)) s_pw = pg;
        if (!s_open) frame_open();
        if (s_ordered && !g_walk_hud && (!box || hit == n)) {
            for (int i = 0; i < n; i++)
                correct_position(&v[i], sx11(key[i]), sx11(key[i] >> 16), dx, dy, hit >= 2 ? pg[i] : 0);
        }
    }
    g_filter = g_smooth && (op & 4) && !box;
    draw(op, n, v, page, clut);
    g_filter = 0; s_pw = 0;
}

void rdr_rect(const uint32_t *w)
{
    uint32_t op = w[0] >> 24, xy = w[1], uv = 0;
    int k = 2, ww, hh;
    if (op & 4) uv = w[k++];
    switch ((op >> 3) & 3) {
    case 0: ww = w[k] & 0x3FF; hh = (w[k] >> 16) & 0x1FF; break;
    case 1: ww = hh = 1; break;
    case 2: ww = hh = 8; break;
    default: ww = hh = 16; break;
    }
    if ((op & 0xFE) == 0x60 && ww >= 512 && hh >= 240) {   /* apaga a tela de carga: o que vem depois a CPU escreve na VRAM */
        int x0 = sx11(xy) + g_rs.off_x, y0 = sx11(xy >> 16) + g_rs.off_y, x1 = x0 + ww - 1, y1 = y0 + hh - 1;
        uint32_t c = w[0]; uint16_t col = (uint16_t)(((c >> 3) & 31) | ((c >> 11) & 31) << 5 | ((c >> 19) & 31) << 10);
        if (x0 < (int)g_rs.clip_x0) x0 = (int)g_rs.clip_x0;
        if (y0 < (int)g_rs.clip_y0) y0 = (int)g_rs.clip_y0;
        if (x1 > (int)g_rs.clip_x1) x1 = (int)g_rs.clip_x1;
        if (y1 > (int)g_rs.clip_y1) y1 = (int)g_rs.clip_y1;
        for (int j = y0; j <= y1; j++) for (int i = x0; i <= x1; i++) g_vram[(j & 511) * 1024 + (i & 1023)] = col;
        if (x1 >= x0 && y1 >= y0) rdr_written(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
    }
    set_target();
    int x = sx11(xy) + g_rs.off_x - s_ox, y = sx11(xy >> 16) + g_rs.off_y - s_oy;
    if (!ww || !hh || x >= s_w || y >= s_h || x + ww <= 0 || y + hh <= 0) return;
    if (!(op & 2)) s_cov += (uint32_t)(ww * hh);
    In v[4];
    for (int i = 0; i < 4; i++) {
        int dx = (i & 1) ? ww : 0, dy = (i & 2) ? hh : 0;
        v[i].x = (float)(x + dx) * s_sx; v[i].y = (float)(y + dy) * s_sy;
        v[i].u = (int)(uv & 0xFF) + dx; v[i].v = (int)((uv >> 8) & 0xFF) + dy;
        v[i].c = w[0] & 0xFFFFFF;
    }
    s_bb[0] = x; s_bb[1] = x + ww; s_bb[2] = y; s_bb[3] = y + hh;
    draw(op, 4, v, g_rs.texpage, uv >> 16);
}

void rdr_line(int x0, int y0, uint32_t c0, int x1, int y1, uint32_t c1, int semi)
{
    set_target();
    float ax = (float)(sx11(x0) + g_rs.off_x - s_ox) * s_sx, ay = (float)(sx11(y0) + g_rs.off_y - s_oy) * s_sy;
    float bx = (float)(sx11(x1) + g_rs.off_x - s_ox) * s_sx, by = (float)(sx11(y1) + g_rs.off_y - s_oy) * s_sy;
    float dx = bx - ax, dy = by - ay, ex, ey;
    if ((dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy)) { ex = 0; ey = s_sy; if (dx < 0) ax += s_sx; else bx += s_sx; }
    else { ex = s_sx; ey = 0; if (dy < 0) ay += s_sy; else by += s_sy; }
    In v[4] = {{ax, ay, 0, 0, c0}, {ax + ex, ay + ey, 0, 0, c0}, {bx, by, 0, 0, c1}, {bx + ex, by + ey, 0, 0, c1}};
    int ix0 = sx11(x0) + g_rs.off_x - s_ox, iy0 = sx11(y0) + g_rs.off_y - s_oy, ix1 = sx11(x1) + g_rs.off_x - s_ox, iy1 = sx11(y1) + g_rs.off_y - s_oy;
    s_bb[0] = ix0 < ix1 ? ix0 : ix1; s_bb[1] = (ix0 < ix1 ? ix1 : ix0) + 1; s_bb[2] = iy0 < iy1 ? iy0 : iy1; s_bb[3] = (iy0 < iy1 ? iy1 : iy0) + 1;
    draw(0x40u & 0xFB | (semi ? 2 : 0), 4, v, g_rs.texpage, 0);
}

/* ---- imagem escrita pela CPU: vira uma textura de fundo ------------------------------------------------------ */
static pvr_ptr_t s_bg[2];
static int s_bgi, s_rgb24;
static uint32_t s_bg_used;
/* pausa: o jogo copia a corrida de um buffer para o outro e a CPU escreve a caixa por cima. A corrida só existe no
   PVR, então o fundo é o último quadro (hold_draw) e da VRAM sai só o retângulo escrito pela CPU */
static int s_px0, s_py0, s_px1, s_py1;
#define PAUSE_TW 256
#define PAUSE_TH 128
static pvr_ptr_t s_pause_tex[2];
static int s_pause_tex_bank;

/* A caixa de pausa é muito menor que o framebuffer. Reserve os dois
   retângulos antes de a cache de texturas da corrida fragmentar a VRAM. */
static int draw_pause_box(int x, int y)
{
    int width = s_px1 - s_px0, height = s_py1 - s_py0;
    if (width <= 0 || height <= 0) return 1;
    if (width > PAUSE_TW || height > PAUSE_TH || s_rgb24) return 0;
    pvr_ptr_t texture = s_pause_tex[s_pause_tex_bank ^= 1];
    if (!texture) return 0;
    static uint16_t line[PAUSE_TW] __attribute__((aligned(32)));
    size_t bytes = (size_t)((width * 2 + 31) & ~31);
    for (int j = 0; j < height; j++) {
        const uint16_t *row = g_vram + ((y + s_py0 + j) & 511) * 1024;
        for (int i = 0; i < width; i++) {
            uint16_t c = row[(x + s_px0 + i) & 1023];
            line[i] = (uint16_t)((c & 31) << 11 | (c & 0x3e0) << 1 | ((c >> 10) & 31));
        }
        for (int i = width; i < (int)(bytes / 2); i++) line[i] = line[width - 1];
        sq_cpy((uint8_t *)texture + j * PAUSE_TW * 2, line, bytes);
    }
    Tex t = {0};
    t.hdr2 = (8u - 3) << 3 | (7u - 3);
    t.hdr3 = PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED | (((uint32_t)texture & 0x00fffff8) >> 3);
    Vert v[4];
    for (int i = 0; i < 4; i++) {
        v[i].x = ((i & 1) ? s_px1 : s_px0) * s_sx;
        v[i].y = ((i & 2) ? s_py1 : s_py0) * s_sy;
        v[i].z = s_z0 * 0.5f;
        v[i].u = (i & 1) ? (float)width / PAUSE_TW : 0;
        v[i].v = (i & 2) ? (float)height / PAUSE_TH : 0;
        v[i].argb = 0xffffffffu;
    }
    put(L_OP, &t, 0, 0, 4, v);
    return 1;
}

static void bg_draw(int x, int y)
{
    if (!s_pause) s_cov += 1 << 20;
    else if (draw_pause_box(x, y)) return;
    int w = s_w > 640 ? 640 : s_w, h = s_h > 256 ? 256 : s_h, tw = w > 512 ? 1024 : 512;
    static uint16_t line[1024] __attribute__((aligned(32)));
    s_bgi ^= 1;
    if (!s_bg[s_bgi] && !(s_bg[s_bgi] = vram_alloc(1024 * 256 * 2))) return;
    s_bg_used = s_frame;
    uint8_t *d = (uint8_t *)s_bg[s_bgi];
    int j0 = 0, i0 = 0, ie = w;
    if (s_pause) {                                /* só o retângulo da caixa */
        j0 = s_py0; if (h > s_py1) h = s_py1;
        i0 = s_px0 & ~15; if (ie > s_px1) ie = s_px1;
        d += j0 * tw * 2;
    }
    for (int j = j0; j < h; j++, d += tw * 2) {
        const uint16_t *s = g_vram + ((y + j) & 511) * 1024;
        if (s_rgb24) {
            const uint8_t *b = (const uint8_t *)(s + x);
            for (int i = 0; i < w; i++, b += 3) line[i] = (uint16_t)((b[0] >> 3) << 11 | (b[1] >> 2) << 5 | b[2] >> 3);
        } else for (int i = i0; i < ie; i++) {
            uint16_t c = s[(x + i) & 1023];
            line[i] = (uint16_t)((c & 31) << 11 | (c & 0x3E0) << 1 | ((c >> 10) & 31));
        }
        sq_cpy(d + i0 * 2, line + i0, (size_t)(((ie - i0) * 2 + 31) & ~31));
    }
    h = s_h > 256 ? 256 : s_h;
    Tex t = {0};
    t.hdr2 = (uint32_t)(ilog2(tw) - 3) << 3 | (8 - 3);
    t.hdr3 = PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED | (((uint32_t)s_bg[s_bgi] & 0x00FFFFF8) >> 3);
    Vert v[4];
    for (int i = 0; i < 4; i++) {
        v[i].flags = PVR_CMD_VERTEX; v[i].x = (i & 1) ? SCR_W : 0; v[i].y = (i & 2) ? SCR_H : 0; v[i].z = s_z0 * 0.5f;
        v[i].u = (i & 1) ? (float)w / tw : 0; v[i].v = (i & 2) ? (float)h / 256.0f : 0;
        v[i].argb = 0xFFFFFFFFu; v[i].oargb = 0;
        if (s_pause) {
            float px = (float)((i & 1) ? s_px1 : s_px0), py = (float)((i & 2) ? s_py1 : s_py0);
            v[i].x = px * s_sx; v[i].y = py * s_sy;
            v[i].u = (px + ((i & 1) ? -0.5f : 0.5f)) / tw; v[i].v = (py + ((i & 2) ? -0.5f : 0.5f)) / 256.0f;
        }
    }
    int sf = g_filter; g_filter = 1;
    put(L_OP, &t, 0, 0, 4, v);
    g_filter = sf;
}

/* quadro de filme: macroblocos YUV 4:2:0 -> conversor do PVR -> textura YUV422 em tela cheia */
static void frame_close(void);
int rdr_movie_frame(const uint8_t *mb, int w, int h)
{
    s_cov += 1 << 20;
    frame_open();                                 /* o quadro anterior já saiu da textura que vai ser regravada */
    s_bgi ^= 1;
    if (!s_bg[s_bgi] && !(s_bg[s_bgi] = vram_alloc(1024 * 256 * 2))) { frame_close(); return 0; }
    s_bg_used = s_frame;
    PVR_SET(PVR_YUV_ADDR, (uint32_t)s_bg[s_bgi] & 0xFFFFFF);
    PVR_SET(PVR_YUV_CFG, (uint32_t)(h / 16 - 1) << 8 | (uint32_t)(w / 16 - 1));
    PVR_GET(PVR_YUV_CFG);
    sq_cpy((void *)PVR_TA_YUV_CONV, mb, (size_t)(w * h * 3 / 2));
    Tex t = {0};
    t.hdr2 = (uint32_t)(ilog2(256) - 3) << 3 | (8 - 3);
    t.hdr3 = PVR_TXRFMT_YUV422 | PVR_TXRFMT_NONTWIDDLED | (((uint32_t)s_bg[s_bgi] & 0x00FFFFF8) >> 3);
    Vert v[4];
    for (int i = 0; i < 4; i++) {
        v[i].flags = PVR_CMD_VERTEX; v[i].x = (i & 1) ? SCR_W : 0; v[i].z = s_z0 * 0.5f;
        v[i].y = (float)(240 + ((i & 2) ? h : -h));
        v[i].u = (i & 1) ? (float)w / 256.0f : 0; v[i].v = (i & 2) ? (float)h / 256.0f : 0;
        v[i].argb = 0xFFFFFFFFu; v[i].oargb = 0;
    }
    int sf = g_filter; g_filter = 1;
    put(L_OP, &t, 0, 0, 4, v);
    g_filter = sf;
    frame_close();
    return 1;
}

static void flush_list(int list, Vert *v, int n)
{
    static Vert blank[5] __attribute__((aligned(32)));
    if (!n) {                                     /* o PVR quer as três listas em toda cena */
        n = 5; v = blank;
        uint32_t *h = (uint32_t *)v;
        h[0] = s_cmd[list]; h[1] = s_m1[list]; h[2] = s_m2_flat[list];
        for (int i = 1; i < 5; i++) { v[i].flags = i == 4 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX; v[i].x = v[i].y = -8.0f; v[i].z = 0.001f; v[i].argb = 0; }
    }
    sq_cpy((void *)PVR_TA_INPUT, v, (size_t)n * 32);
}

static int s_shown_x = -1, s_shown_y;             /* buffer na tela */
static uint32_t s_shown_scene;

static float s_zk;
static void z_back(Vert *v, int n)                /* atrás de tudo o que vier */
{
    for (; n--; v++) if ((v->flags >> 29) == 7) v->z *= s_zk;
}
static void hold_draw(void)
{
    int b = s_bank ^ 1;
    if (s_ordered) {
        s_base.held = 1;
        if (s_base.bg) s_bg_used = s_frame;
        if (s_base.op) sq_cpy((void *)PVR_TA_INPUT, s_opb[b], (size_t)s_base.op * 32);
        g_st_held++;
        return;
    }
    if (s_base.zmax > s_z0 * 0.125f || s_base.zmax < s_z0 * 0.001f) {
        s_zk = s_z0 * 0.0625f / s_base.zmax; s_base.zmax *= s_zk;
        z_back(s_opb[b], s_base.op); z_back(s_ptb[b], s_base.pt); z_back(s_trb[b], s_base.tr);
    }
    s_base.held = 1;
    if (s_base.bg) s_bg_used = s_frame;
    if (s_base.op) { op_flush(); sq_cpy((void *)PVR_TA_INPUT, s_opb[b], (size_t)s_base.op * 32); }
    g_st_held++;
}

#include "dc_notice_img.h"
static void notice_draw(void)                     /* "port da comunidade": só nos primeiros 8 s, por cima de tudo */
{
    static pvr_ptr_t tex; static uint64_t t0; static int st;
    if (st == 5) return;
    uint64_t now = timer_ms_gettime64();
    if (!st) {
        if (!(tex = vram_alloc(512 * 128 * 2))) { st = 5; return; }
        static uint16_t l[512] __attribute__((aligned(32)));
        for (int y = 0; y < 128; y++) {
            for (int x = 0; x < 512; x++) { int a = y < NOTICE_H ? k_notice_a4[(y * NOTICE_W + x) >> 1] >> ((x & 1) * 4) & 15 : 0; l[x] = (uint16_t)(0xF000 | a << 8 | a << 4 | a); }
            sq_cpy((uint8_t *)tex + y * 1024, l, 1024);
        }
        t0 = now; st = 1;
    }
    uint32_t t = (uint32_t)(now - t0);
    if (st >= 2 || t >= 8000) { if (++st == 5) vm_release(tex); return; }
    Tex x = {0};
    x.hdr2 = (uint32_t)(ilog2(512) - 3) << 3 | (uint32_t)(ilog2(128) - 3);
    x.hdr3 = PVR_TXRFMT_ARGB4444 | PVR_TXRFMT_NONTWIDDLED | (((uint32_t)tex & 0x00FFFFF8) >> 3);
    Vert v[4];
    for (int i = 0; i < 4; i++) {
        v[i].flags = PVR_CMD_VERTEX; v[i].x = (i & 1) ? 576 : 64; v[i].y = (i & 2) ? 380 + NOTICE_H : 380; v[i].z = 120000.0f;
        v[i].u = (i & 1) ? 1 : 0; v[i].v = (i & 2) ? NOTICE_H / 128.0f : 0; v[i].oargb = 0;
        v[i].argb = (t > 7500 ? (8000 - t) * 255 / 500 : 255u) << 24 | 0xFFFFFF;
    }
    put(L_TR, &x, 0, 0, 4, v);
}

/* menu inicial, "MOSTRAR TRAVADAS": na corrida, a causa do último quadro acima de 100 ms fica escrita na tela */
int g_diag;
#ifndef DIAG_US
#define DIAG_US 100000
#endif
static pvr_ptr_t s_dg_tex; static int s_dg_on;
/* A fonte da BIOS fica no barramento do leitor de disco: usá-la com uma leitura em curso trava. As letras são copiadas no início. */
static uint16_t (*s_dg_font)[24];
static void diag_init(void)
{
    static uint16_t c[24 * 12];
    s_dg_tex = vm_malloc(512 * 64 * 2);
    s_dg_font = calloc(96, sizeof *s_dg_font);
    if (!s_dg_tex || !s_dg_font) { g_diag = 0; return; }
    for (int i = 0; i < 96; i++) {
        memset(c, 0, sizeof c);
        bfont_draw_ex(c, 12, 1, 0, 16, true, 32 + i, false, false);
        for (int p = 0; p < 24 * 12; p++) if (c[p]) s_dg_font[i][p / 12] |= (uint16_t)(1 << (p % 12));
    }
}
static void diag_note(uint32_t us, uint32_t wait, uint32_t cdr, uint32_t gpu, uint32_t tex, uint32_t au, uint32_t pvr)
{
    static uint16_t b[512 * 48] __attribute__((aligned(32))); static int n;
    char l[2][64];
    snprintf(l[0], 43, "TRAVOU %u ms  n%d  pvr %u  vram %uK", us / 1000, ++n, pvr / 1000, vm_available() >> 10);
    snprintf(l[1], 43, "disco %u/%u des %u tex %u som %u", wait / 1000, cdr / 1000, gpu / 1000, tex / 1000, au / 1000);
    memset(b, 0, sizeof b);
    for (int i = 0; i < 2; i++)
        for (int k = 0; l[i][k]; k++)
            for (int y = 0; y < 24; y++) { int g = s_dg_font[(l[i][k] - 32) & 127][y]; for (int x = 0; x < 12; x++) if (g >> x & 1) b[(i * 24 + y) * 512 + k * 12 + x] = 0xFFE0; }
    sq_cpy(s_dg_tex, b, sizeof b); s_dg_on = 1;
}
static void diag_draw(void)
{
    if (!s_dg_on || !s_ordered) return;
    Tex x = {0};
    x.hdr2 = (uint32_t)(ilog2(512) - 3) << 3 | (uint32_t)(ilog2(64) - 3);
    x.hdr3 = PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED | (((uint32_t)s_dg_tex & 0x00FFFFF8) >> 3);
    Vert v[4];
    for (int i = 0; i < 4; i++) {
        v[i].flags = PVR_CMD_VERTEX; v[i].x = (i & 1) ? 576 : 64; v[i].y = (i & 2) ? 448 : 400; v[i].z = 120000.0f;
        v[i].u = (i & 1) ? 1 : 0; v[i].v = (i & 2) ? 0.75f : 0; v[i].oargb = 0; v[i].argb = 0xFFFFFFFF;
    }
    put(L_TR, &x, 0, 0, 4, v);
}

static void trace_frame(void)
{
    extern uint32_t g_trace_disk_us, g_trace_disk_reads, g_trace_audio_us;
    extern uint32_t g_vblank_count;
    extern uint64_t g_gpu_us;
    static uint64_t last_us, last_gpu, report_at;
    static uint32_t last_disk, last_reads, last_audio, last_wait, last_conv;
    static uint32_t total, slow, severe, max_us, max_gpu, max_disk, max_reads;
    static uint32_t max_audio, max_wait, max_conv, max_vb, last_vm, max_vm, all_vm;
    extern uint32_t g_trace_cdwait_us, g_trace_cdread_us; static uint32_t last_cw, max_cw, last_cr;
    uint64_t now = timer_us_gettime64(), gpu = g_gpu_us;
    uint32_t disk = g_trace_disk_us, reads = g_trace_disk_reads, audio = g_trace_audio_us;
    if (last_us && now - last_us < 1000000) {
        uint32_t us = (uint32_t)(now - last_us);
        static uint32_t ln, ls, lu, lb;
        if (g_diag && s_ordered && us > DIAG_US)
            diag_note(us, g_trace_cdwait_us - last_cw, g_trace_cdread_us - last_cr, (uint32_t)(gpu - last_gpu), g_tc_us - lu, audio - last_audio, g_st_wait_us - last_wait);
        if (us > 45000) {
            logf_("[QUADRO] vb=%u us=%u gpu=%u som=%u pvr=%u cdw=%u nova=%u refeita=%u conv=%u kb=%u livre=%u\n", g_vblank_count, us, (uint32_t)(gpu - last_gpu),
                audio - last_audio, g_st_wait_us - last_wait, g_trace_cdwait_us - last_cw, g_tc_new - ln, g_tc_stale - ls, g_tc_us - lu, (g_st_convb - lb) >> 10, vm_available() >> 10);
            now = timer_us_gettime64();
        }
        ln = g_tc_new; ls = g_tc_stale; lu = g_tc_us; lb = g_st_convb;
        total++;
        slow += us > 50000; all_vm += g_st_vmreads - last_vm;
        if (g_st_vmreads - last_vm > max_vm) max_vm = g_st_vmreads - last_vm;
        severe += us > 75000;
        if (us > max_us) {
            max_cw = g_trace_cdwait_us - last_cw;
            max_us = us; max_gpu = (uint32_t)(gpu - last_gpu);
            max_disk = disk - last_disk; max_reads = reads - last_reads;
            max_audio = audio - last_audio; max_vb = g_vblank_count;
            max_wait = g_st_wait_us >= last_wait ? g_st_wait_us - last_wait : g_st_wait_us;
            max_conv = g_st_conv >= last_conv ? g_st_conv - last_conv : g_st_conv;
        }
    }
    if (!report_at) report_at = now + 2000000;
    else if (now >= report_at && total) {
        logf_("[HITCH] vb=%u n=%u gt50=%u gt75=%u peak=%u at=%u gpu=%u cd=%u/%u audio=%u wait=%u tex=%u cdwait=%u vmreads=%u/%u\n",
            g_vblank_count, total, slow, severe, max_us, max_vb, max_gpu, max_reads, max_disk,
            max_audio, max_wait, max_conv, max_cw, max_vm, all_vm);
        max_vm = all_vm = 0;
        total = slow = severe = max_us = 0;
        report_at = now + 2000000;
    }
    last_us = now; last_gpu = gpu; last_disk = disk; last_reads = reads; last_audio = audio;
    last_wait = g_st_wait_us; last_conv = g_st_conv; last_vm = g_st_vmreads; last_cw = g_trace_cdwait_us; last_cr = g_trace_cdread_us;
}

static void frame_close(void)
{
    if (!s_open) return;
    notice_draw();
    diag_draw();
    int hold = s_cov < (uint32_t)(s_w * s_h) / 2 && s_base.ok && s_base.ordered == s_ordered;
    if (!hold) s_pause = 0;
    s_cov = 0;
    if (s_ordered) {
        pvr_list_begin(PVR_LIST_OP_POLY); flush_list(L_OP, 0, 0); pvr_list_finish();
        pvr_list_begin(PVR_LIST_PT_POLY); flush_list(L_PT, 0, 0); pvr_list_finish();
        pvr_list_begin(PVR_LIST_TR_POLY);
        if (hold) hold_draw();
        if (n_op) op_flush(); else if (!hold || !s_base.op) flush_list(L_TR, 0, 0);
        pvr_list_finish();
    } else {
        if (hold) hold_draw();
        op_flush();
        pvr_list_finish();
        pvr_list_begin(PVR_LIST_PT_POLY);
        if (hold && s_base.pt) flush_list(L_PT, s_ptb[s_bank ^ 1], s_base.pt);
        flush_list(L_PT, s_pt, n_pt); pvr_list_finish();
        pvr_list_begin(PVR_LIST_TR_POLY);
        if (hold && s_base.tr) flush_list(L_TR, s_trb[s_bank ^ 1], s_base.tr);
        flush_list(L_TR, s_tr, n_tr); pvr_list_finish();
    }
    pvr_scene_finish();
    if (!hold) {
        s_base.ordered = s_ordered;
        s_base.ok = !s_op_wrap; s_base.bg = s_bg_used == s_frame; s_base.held = 0; s_base.frame = s_frame;
        if (s_zmax > g_st_zmax) g_st_zmax = s_zmax;
        s_base.zmax = s_zmax;
        s_base.op = n_op; s_base.pt = n_pt; s_base.tr = n_tr; s_bank ^= 1;
    }
    s_open = 0; s_frame++; g_st_scenes++;
    trace_frame();
    if (s_frame - s_bg_used > 20)                 /* corrida: as duas telas de fundo devolvem 1 MB */
        for (int i = 0; i < 2; i++) if (s_bg[i]) { vm_release(s_bg[i]); s_bg[i] = 0; }
}

/* na pausa o jogo escreve e troca sem esperar o retraço; mostrar todas as trocas prenderia o relógio dele */
static int pause_skip(void)
{
    static uint64_t last;
    if (!s_pause) return 0;
    uint64_t now = timer_ms_gettime64();
    if (now - last < 50) return 1;
    last = now;
    return 0;
}

/* o jogo passou a mostrar o buffer (x, y): o quadro montado vai para o PVR */
void rdr_flip(void)
{
    int x, y, w, h;
    gpu_display(&x, &y, &w, &h);
    Buf *b = buf_get(x, y);
    s_shown_x = x; s_shown_y = y;
    if (s_open || (b->dirty && !pause_skip())) {
        frame_open();
        if (b->dirty) { bg_draw(x, y); b->dirty = 0; }
        frame_close();
        s_shown_scene = s_frame;
    }
}

void rdr_vblank(int x, int y, int w, int h, int off, int rgb24)
{
    extern void dc_crash_frame_tick(void), dc_vblank(void);
    dc_crash_frame_tick(); dc_vblank();
    if (w != s_w || h != s_h) { s_pause = 0; s_w = w; s_h = h; s_sx = (float)SCR_W / (float)w; s_sy = (float)SCR_H / (float)h; }
#ifdef DC_HITCH
    static int last_w, last_h, last_rgb24, last_off;
    if (w != last_w || h != last_h || rgb24 != last_rgb24 || off != last_off) {
        extern uint32_t g_vblank_count;
        logf_("[VIDEO] vb=%u %dx%d rgb24=%d off=%d\n", g_vblank_count, w, h, rgb24, off);
        last_w=w; last_h=h; last_rgb24=rgb24; last_off=off;
    }
#endif
    s_rgb24 = rgb24;
    Buf *b = buf_get(x, y);
    if (off) return;
    /* a CPU escreveu direto no buffer que está na tela (barra de carga, filme sem troca) */
    if (b->dirty && !s_open && !pause_skip()) { frame_open(); bg_draw(x, y); b->dirty = 0; frame_close(); }
}

void rdr_written(int x, int y, int w, int h)
{
    s_wcount++;
    for (int by = y >> 5; by <= (y + h - 1) >> 5; by++)
        for (int bx = x >> 6; bx <= (x + w - 1) >> 6; bx++) s_gen[by & 15][bx & 15] = s_wcount;
    for (int i = 0; i < n_buf; i++) {
        Buf *b = &s_buf[i];
        int bw = s_rgb24 ? s_w * 3 / 2 : s_w;
        if (x < b->x + bw && x + w > b->x && y < b->y + s_h && y + h > b->y) {
            b->dirty = 1;
            if (!s_pause) continue;
            int x0 = x - b->x, y0 = y - b->y, x1 = x0 + w, y1 = y0 + h;
            if (x0 < 0) x0 = 0;
            if (y0 < 0) y0 = 0;
            if (x1 > s_w) x1 = s_w;
            if (y1 > s_h) y1 = s_h;
            if (x0 < s_px0) s_px0 = x0;
            if (y0 < s_py0) s_py0 = y0;
            if (x1 > s_px1) s_px1 = x1;
            if (y1 > s_py1) s_py1 = y1;
        }
    }
}

int rdr_fill(int x, int y, int w, int h, uint16_t col) { (void)x; (void)y; (void)col; s_cov += (uint32_t)(w * h); return 0; }
void rdr_list_done(void)
{
    extern int g_walk_hud;
    if (g_walk_hud) s_last_hud_frame = s_frame;
#ifdef DC_HITCH
    static int hud_seen;
    if (g_walk_hud && !hud_seen) {
        extern uint32_t g_vblank_count;
        logf_("[RACE HUD] vb=%u\n", g_vblank_count);
        hud_seen=1;
    }
#endif
    pg_list_done();
}

void rdr_copy(int sx, int sy, int dx, int dy, int w, int h)
{
    if (w >= s_w && h >= s_h) frame_close();      /* o quadro da corrida ainda em montagem */
    if (w >= s_w && h >= s_h && s_base.ok && !s_base.bg) {
        if (!s_pause) { s_px0 = s_py0 = 4096; s_px1 = s_py1 = 0; }
        buf_get(dx, dy);                    /* o jogo pode escrever antes do primeiro flip */
        s_pause = 1;
        return;
    }
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            g_vram[((dy + j) & 511) * 1024 + ((dx + i) & 1023)] = g_vram[((sy + j) & 511) * 1024 + ((sx + i) & 1023)];
    rdr_written(dx, dy, w, h);
}

/* o jogo lê a tela (pausa): a última imagem do PVR volta reduzida para a VRAM do PS1 */
void rdr_readback(int x, int y, int w, int h)
{
    if (x >= 640 && s_w <= 320) return;           /* área de texturas */
    pvr_wait_render_done();
    static uint32_t line[SCR_W / 2];
    const uint8_t *fb = (const uint8_t *)(PVR_RAM_BASE + (PVR_GET(0x0050) & 0x7FFFFF));   /* FB_R_SOF1 */
    logf_("readback %d,%d %dx%d\n", x, y, w, h);
    int ox = s_shown_x, oy = s_shown_y;
    for (int j = 0; j < h; j++) {
        int py = y + j - oy;
        if (py < 0 || py >= s_h) continue;
        const uint32_t *s = (const uint32_t *)(fb + (int)(py * s_sy) * SCR_W * 2);
        for (int i = 0; i < SCR_W / 2; i++) line[i] = s[i];
        for (int i = 0; i < w; i++) {
            int px = x + i - ox;
            if (px < 0 || px >= s_w) continue;
            uint16_t c = ((uint16_t *)line)[(int)(px * s_sx)];
            g_vram[(y + j) * 1024 + x + i] = (uint16_t)((c >> 11) | ((c >> 6) & 31) << 5 | (c & 31) << 10);
        }
    }
}

void rdr_init(void)
{
    pvr_init_params_t p = {{PVR_BINSIZE_16, PVR_BINSIZE_0, PVR_BINSIZE_32, PVR_BINSIZE_0, PVR_BINSIZE_16},
                           512 * 1024, 0, 0, 1, 2};
    pvr_init(&p);
    vm_init();
    if (g_diag) diag_init();
    for (int i = 0; i < 2; i++) s_pause_tex[i] = vm_malloc(PAUSE_TW * PAUSE_TH * 2);
    pvr_set_zclip(1e-12f);                        /* plano de fundo atrás até do quadro levado junto (hold_draw) */
    pvr_set_bg_color(0, 0, 0);
    for (int i = 1; i < 513; i++) s_lg[i] = (uint8_t)(31 - __builtin_clz(i));
    dbglog_set_level(DBG_ERROR);
    s_lru.older = s_lru.newer = &s_lru;
    for (int i = 0; i < TEX_MAX; i++) { s_tex[i].next = s_freet; s_freet = &s_tex[i]; }
    for (int i = 0; i < 256; i++) { uint16_t r = 0; for (int b = 0; b < 8; b++) if (i & (1 << b)) r |= 1 << (2 * b); s_tw[i] = r; }
    for (int i = 0; i < 32; i++) { gain_tab[0][i] = i; int a = (i * 3 + 1) / 2, c = i * 2; gain_tab[1][i] = a > 31 ? 31 : a; gain_tab[2][i] = c > 31 ? 31 : c; }
    static const int lists[3] = {PVR_LIST_OP_POLY, PVR_LIST_PT_POLY, PVR_LIST_TR_POLY};
    for (int l = 0; l < 3; l++) {                 /* cabeçalhos-modelo do próprio KOS */
        pvr_poly_cxt_t c;
        pvr_poly_hdr_t h __attribute__((aligned(32)));
        pvr_poly_cxt_col(&c, lists[l]);
        c.gen.culling = PVR_CULLING_NONE; c.depth.comparison = PVR_DEPTHCMP_GEQUAL;
        pvr_poly_compile(&h, &c);
        s_cmd[l] = ((uint32_t *)&h)[0]; s_m1[l] = ((uint32_t *)&h)[1]; s_m2_flat[l] = ((uint32_t *)&h)[2];
        pvr_poly_cxt_txr(&c, lists[l], PVR_TXRFMT_ARGB1555 | PVR_TXRFMT_TWIDDLED, 8, 8, s_bg, PVR_FILTER_NEAREST);
        c.gen.culling = PVR_CULLING_NONE; c.depth.comparison = PVR_DEPTHCMP_GEQUAL;
        c.txr.env = PVR_TXRENV_MODULATEALPHA;
        pvr_poly_compile(&h, &c);
        s_m2_tex[l] = ((uint32_t *)&h)[2] & ~(0x3Fu | 3u << 15 | 3u << 13);
    }
    pvr_poly_cxt_t ordered;
    pvr_poly_hdr_t header __attribute__((aligned(32)));
    pvr_poly_cxt_col(&ordered, PVR_LIST_TR_POLY);
    ordered.gen.culling = PVR_CULLING_NONE;
    ordered.depth.comparison = PVR_DEPTHCMP_ALWAYS;
    ordered.depth.write = PVR_DEPTHWRITE_DISABLE;
    ordered.gen.alpha = PVR_ALPHA_ENABLE;
    pvr_poly_compile(&header, &ordered);
    s_ord_cmd = ((uint32_t *)&header)[0]; s_ord_m1 = ((uint32_t *)&header)[1]; s_ord_flat = ((uint32_t *)&header)[2];
    pvr_poly_cxt_txr(&ordered, PVR_LIST_TR_POLY, PVR_TXRFMT_ARGB1555 | PVR_TXRFMT_TWIDDLED, 8, 8, s_bg, PVR_FILTER_NEAREST);
    ordered.txr.env = PVR_TXRENV_MODULATEALPHA;
    ordered.txr.alpha = PVR_TXRALPHA_ENABLE;
    ordered.gen.alpha = PVR_ALPHA_ENABLE;
    pvr_poly_compile(&header, &ordered);
    s_ord_tex = ((uint32_t *)&header)[2] & ~(0x3fu | 3u << 15 | 3u << 13);
    logf_("pvr: %u KB livres para texturas\n", (unsigned)(vm_available() / 1024));
}
