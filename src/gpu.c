/* GPU do PS1: comandos, transferências de VRAM e registradores de tela (a partir do gpu.c do nfs3-psp-recomp).
 * Quem desenha é o renderer (plat.h rdr_*). */
#include <string.h>
#include "rt.h"
#include "game.h"
#include "gpu.h"
#include "raster.h"
#include "plat.h"

uint16_t g_vram[1024 * 512] __attribute__((aligned(32)));
RasterState g_rs;
uint32_t g_prims, g_vram_uploads, g_ot_entries, g_ot_empty, g_walk_aborts;
int g_walk_hud;

static uint32_t g_fifo[16];
static int g_fifo_n, g_fifo_need, g_polyline;
static int g_xfer_dir;               /* 0 nada, 1 CPU->VRAM, 2 VRAM->CPU */
static int g_xx, g_xy, g_xw, g_xh, g_xi;
static uint32_t g_disp_x, g_disp_y, g_disp_mode, g_hrange = 0xC60260, g_vrange = 0x3FC10;
static uint32_t g_status = 0x14802000u;

void gpu_init(void) { memset(&g_rs, 0, sizeof g_rs); g_rs.clip_x1 = 1023; g_rs.clip_y1 = 511; rdr_init(); }

static int cmd_len(uint32_t cmd)
{
    uint32_t op = cmd >> 24;
    switch (op >> 5) {
    case 1: {
        int verts = (op & 8) ? 4 : 3, per = 1 + ((op & 4) ? 1 : 0) + ((op & 0x10) ? 1 : 0);
        return 1 + verts * per - ((op & 0x10) ? 1 : 0);
    }
    case 2: return (op & 8) ? -1 : (op & 0x10) ? 4 : 3;
    case 3: return 2 + ((op & 4) ? 1 : 0) + (((op >> 3) & 3) == 0);
    case 4: return 4;
    case 5: case 6: return 3;
    }
    return op == 0x02 ? 3 : 1;
}

static int g_xfer_total;
static uint32_t xfer_put(const uint32_t *w, uint32_t n)
{
    int total = g_xw * g_xh, col = g_xi % g_xw, row = g_xi / g_xw;
    uint32_t i = 0;
    if (!((g_xx | g_xw | col) & 1) && g_xx + g_xw <= 1024) {
        while (i < n && g_xi < total) {
            uint32_t *d = (uint32_t *)&g_vram[((g_xy + row) & 511) * 1024 + g_xx + col];
            uint32_t k = (uint32_t)(g_xw - col) >> 1;
            if (k > n - i) k = n - i;
            memcpy(d, w + i, k * 4);
            i += k; g_xi += (int)k * 2; col += (int)k * 2;
            if (col == g_xw) { col = 0; row++; }
        }
        if (g_xi > total) g_xi = total;
    }
    while (i < n && g_xi < total) {
        uint32_t v = w[i++];
        for (int h = 0; h < 2 && g_xi < total; h++, v >>= 16) {
            g_vram[((g_xy + row) & 511) * 1024 + ((g_xx + col) & 1023)] = (uint16_t)v;
            g_xi++;
            if (++col == g_xw) { col = 0; row++; }
        }
    }
    if (g_xi >= total) { g_xfer_dir = 0; g_vram_uploads++; rdr_written(g_xx, g_xy, g_xw, g_xh); }
    return i;
}

static void exec(const uint32_t *f)
{
    uint32_t c = f[0], op = c >> 24;
    if (op >= 0x20 && op < 0x80) {
        g_prims++;
        if (op < 0x40) rdr_poly(f);
        else if (op < 0x60) {
            int gour = op & 0x10;
            uint32_t c1 = gour ? f[2] : c, p1 = gour ? f[3] : f[2];
            rdr_line((int)(f[1] & 0xFFFF), (int)(f[1] >> 16), c & 0xFFFFFF, (int)(p1 & 0xFFFF), (int)(p1 >> 16),
                     c1 & 0xFFFFFF, (op & 2) != 0);
        } else rdr_rect(f);
        return;
    }
    switch (op) {
    case 0xE1: g_rs.texpage = c & 0xFFF; g_status = (g_status & ~0x7FFu) | (c & 0x7FF); return;
    case 0xE2:
        g_rs.tw_mask_x = c & 31; g_rs.tw_mask_y = (c >> 5) & 31;
        g_rs.tw_off_x = (c >> 10) & 31; g_rs.tw_off_y = (c >> 15) & 31;
        return;
    case 0xE3: g_rs.dirty = 1; g_rs.clip_x0 = c & 0x3FF; g_rs.clip_y0 = (c >> 10) & 0x1FF; return;
    case 0xE4: g_rs.dirty = 1; g_rs.clip_x1 = c & 0x3FF; g_rs.clip_y1 = (c >> 10) & 0x1FF; return;
    case 0xE5: g_rs.off_x = ((int32_t)(c << 21)) >> 21; g_rs.off_y = ((int32_t)(c << 10)) >> 21; return;
    case 0xE6:
        g_rs.mask_set = (c & 1) ? 0x8000 : 0;
        g_rs.mask_check = (c >> 1) & 1;
        g_status = (g_status & ~0x1800u) | ((c & 3) << 11);
        return;
    case 0x02: {
        int x = f[1] & 0x3F0, y = (f[1] >> 16) & 0x1FF, w = ((f[2] & 0x3FF) + 15) & ~15, h = (f[2] >> 16) & 0x1FF;
        uint16_t col = (uint16_t)(((c >> 3) & 0x1F) | (((c >> 11) & 0x1F) << 5) | (((c >> 19) & 0x1F) << 10));
        if (rdr_fill(x, y, w, h, col)) return;
        for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++) g_vram[((y + j) & 511) * 1024 + ((x + i) & 1023)] = col;
        rdr_written(x, y, w, h);
        return;
    }
    }
    if ((op >> 5) == 5 || (op >> 5) == 6) {
        g_xx = f[1] & 0x3FF; g_xy = (f[1] >> 16) & 0x1FF;
        g_xw = f[2] & 0x3FF; g_xh = (f[2] >> 16) & 0x1FF;
        if (!g_xw) g_xw = 1024;
        if (!g_xh) g_xh = 512;
        g_xi = 0; g_xfer_total = g_xw * g_xh;
        g_xfer_dir = (op >> 5) == 5 ? 1 : 2;
        if (g_xfer_dir == 2) rdr_readback(g_xx, g_xy, g_xw, g_xh);
        return;
    }
    if ((op >> 5) == 4) {
        int sx = f[1] & 0x3FF, sy = (f[1] >> 16) & 0x1FF, dx = f[2] & 0x3FF, dy = (f[2] >> 16) & 0x1FF;
        int w = f[3] & 0x3FF, h = (f[3] >> 16) & 0x1FF;
        rdr_copy(sx, sy, dx, dy, w ? w : 1024, h ? h : 512);
    }
}

static uint32_t g_pl_col, g_pl_xy, g_pl_pending_col;
static int g_pl_gour, g_pl_have_xy, g_pl_expect_col;

static void polyline_word(uint32_t v)
{
    if ((v & 0xF000F000u) == 0x50005000u && g_pl_have_xy) { g_polyline = 0; return; }
    if (g_pl_gour && g_pl_expect_col) { g_pl_pending_col = v & 0xFFFFFF; g_pl_expect_col = 0; return; }
    uint32_t col = g_pl_gour ? g_pl_pending_col : g_pl_col;
    if (g_pl_have_xy)
        rdr_line((int)(g_pl_xy & 0xFFFF), (int)(g_pl_xy >> 16), g_pl_col, (int)(v & 0xFFFF), (int)(v >> 16), col,
                 (g_fifo[0] >> 25) & 1);
    g_pl_xy = v;
    g_pl_col = col;
    g_pl_have_xy = 1;
    if (g_pl_gour) g_pl_expect_col = 1;
}

/* imagem enviada palavra por palavra (menu de pausa): junta em blocos antes de copiar */
static uint32_t g_xb[64];
static int g_xbn;
static void xb_flush(void) { int n = g_xbn; g_xbn = 0; if (n && g_xfer_dir == 1) xfer_put(g_xb, (uint32_t)n); }

void gpu_gp0(uint32_t v)
{
    if (g_xfer_dir == 1) {
        g_xb[g_xbn++] = v;
        if (g_xbn == 64 || g_xi + g_xbn * 2 >= g_xfer_total) xb_flush();
        return;
    }
    if (g_polyline) { polyline_word(v); return; }
    if (g_fifo_n == 0) {
        int n = cmd_len(v);
        if (n < 0) {
            g_polyline = 1;
            g_fifo[0] = v;
            g_pl_gour = (v >> 28) & 1;
            g_pl_col = g_pl_pending_col = v & 0xFFFFFF;
            g_pl_have_xy = g_pl_expect_col = 0;
            g_prims++;
            return;
        }
        g_fifo_need = n;
    }
    g_fifo[g_fifo_n++] = v;
    if (g_fifo_n >= g_fifo_need) { g_fifo_n = 0; exec(g_fifo); }
}

void gpu_packet(const uint32_t *w, uint32_t n)
{
    uint32_t i = 0;
    xb_flush();
    while (i < n) {
        if (g_xfer_dir == 1) { i += xfer_put(w + i, n - i); continue; }
        if (g_polyline || g_fifo_n) { gpu_gp0(w[i++]); continue; }
        int len = cmd_len(w[i]);
        if (len < 0 || i + (uint32_t)len > n) { gpu_gp0(w[i++]); continue; }
        exec(&w[i]);
        i += (uint32_t)len;
    }
}

uint32_t gpu_read(void)
{
    uint32_t px[2] = {0, 0};
    if (g_xfer_dir != 2) return 0;
    for (int i = 0; i < 2; i++, g_xi++)
        px[i] = g_vram[((g_xy + g_xi / g_xw) & 511) * 1024 + ((g_xx + g_xi % g_xw) & 1023)];
    if (g_xi >= g_xw * g_xh) g_xfer_dir = 0;
    return px[0] | (px[1] << 16);
}

void gpu_gp1(uint32_t v)
{
    switch ((v >> 24) & 0x3F) {
    case 0x00: g_fifo_n = 0; g_xbn = 0; g_xfer_dir = 0; g_polyline = 0; g_status = 0x14802000u; break;
    case 0x01: g_fifo_n = 0; g_xbn = 0; g_xfer_dir = 0; g_polyline = 0; break;
    case 0x03: g_status = (g_status & ~0x800000u) | ((v & 1) << 23); break;
    case 0x04: g_status = (g_status & ~0x60000000u) | ((v & 3) << 29); break;
    case 0x05: {
        uint32_t x = v & 0x3FE, y = (v >> 10) & 0x1FF;
        if (x != g_disp_x || y != g_disp_y) { g_disp_x = x; g_disp_y = y; rdr_flip(); }
        break;
    }
    case 0x06: g_hrange = v & 0xFFFFFF; break;
    case 0x07: g_vrange = v & 0xFFFFF; break;
    case 0x08:
        g_disp_mode = v & 0xFF;
        g_status = (g_status & ~0x7F4000u) | ((v & 0x3F) << 17) | ((v & 0x40) << 10) | ((v & 0x80) << 7);
        break;
    }
}

/* Sempre pronta para comandos, leitura e DMA. */
uint32_t gpu_status(void) { return (g_status & ~0x1E000000u) | 0x1C000000u | (g_xfer_dir == 2 ? 0x08000000u : 0); }

/* área da VRAM que está na tela */
void gpu_display(int *x, int *y, int *w, int *h)
{
    static const int hres[4] = {256, 320, 512, 640}, div[4] = {10, 8, 5, 4};
    int wd = (g_disp_mode & 0x40) ? 368 : hres[g_disp_mode & 3], d = (g_disp_mode & 0x40) ? 7 : div[g_disp_mode & 3];
    int vis = (((int)((g_hrange >> 12) & 0xFFF) - (int)(g_hrange & 0xFFF)) / d + 2) & ~3;
    if (vis >= 64 && vis < wd) wd = vis;
    *x = (int)g_disp_x; *y = (int)g_disp_y; *w = wd;
    *h = (g_disp_mode & 0x04) && (g_disp_mode & 0x20) ? 480 : 240;
}

void gpu_present(void)
{
    int x, y, w, h;
    gpu_display(&x, &y, &w, &h);
    rdr_vblank(x, y, w, h, (g_status & 0x800000u) != 0, (g_disp_mode & 0x10) != 0);
}

/* DMA2 em lista encadeada (ordering table) */
void gpu_walk(uint32_t madr)
{
    g_walk_hud = NFS3_HUD_OT && (madr & 0x1FFFFC) == NFS3_HUD_OT;
    uint32_t a = madr, guard = 0, npk = 0;
    for (;;) {
        uint32_t hdr = *(uint32_t *)(g_ram + a), skipped = 0;
        while (!(hdr >> 24) && !(hdr & 0x800000) && skipped < 0x40000) {
            a = hdr & 0x1FFFFC;
            hdr = *(uint32_t *)(g_ram + a);
            skipped++;
        }
        g_ot_entries += skipped + 1;
        g_ot_empty += skipped;
        guard += skipped;
        uint32_t n = hdr >> 24;
        if (n) {
            if (a + 4 + 4 * n <= PSX_RAM_SIZE) gpu_packet((const uint32_t *)(g_ram + a + 4), n);
            else for (uint32_t i = 0; i < n; i++) gpu_gp0(*(uint32_t *)(g_ram + ((a + 4 + 4 * i) & 0x1FFFFC)));
            npk++;
            if ((hdr & 0x1FFFFC) == a && !(hdr & 0x800000)) { g_walk_aborts++; break; }
        }
        if ((hdr & 0x800000)) break;
        if (npk >= 32768 || ++guard > 0x40000) { g_walk_aborts++; break; }
        a = hdr & 0x1FFFFC;
    }
    rdr_list_done();
    g_walk_hud = 0;
}
