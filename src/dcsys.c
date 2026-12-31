/* Sistema do Dreamcast: vibração, save na VMU, tela da VMU, reset pelo controle.
 *
 * O jogo grava num memory card de 128 KB em RAM (card.c, cardfs.c). Aqui essa imagem é comprimida (LZ4 simples) e
 * vai para um arquivo da VMU pouco depois da última gravação, em outra thread. Sem VMU, o jogo vê "sem cartão". */
#include <kos.h>
#include <dc/maple/purupuru.h>
#include <dc/maple/vmu.h>
#include <dc/fs_vmu.h>
#include <dc/vmu_pkg.h>
#include <dc/vmufs.h>
#include <string.h>
#include <stdlib.h>
#include "rt.h"
#include "plat.h"
#include "card.h"
#include "savedata.h"
#if __has_include("dc_vmu_icon.h") && __has_include("dc_vmu_art.h")   /* tools/make_vmu_art.py: saem do disco, não são publicados */
#include "dc_vmu_icon.h"
#include "dc_vmu_art.h"
#else
static const uint16_t k_vmu_icon_pal[16] = {0xF000, 0xFFFF};
static const uint8_t k_vmu_icon_data[512];
static const uint8_t __attribute__((aligned(4))) k_vmu_lcd[192];
#endif

/* ---- vibração --------------------------------------------------------------------------------------------------- */
static volatile int m_small, m_large;
static volatile uint64_t m_seen;
void plat_rumble(int s, int l) { m_small = s; m_large = l; m_seen = timer_ms_gettime64(); }

/* O jogo não vibra. Aqui a força sai da batida: mudança brusca da velocidade do carro do jogador (m/s em 16.16,
 * 0x800F9B6C). Freada e aceleração ficam abaixo de 0,6 m/s por passo. Também mantém tudo liberado, se pedido. */
int g_unlock;
void dc_vblank(void)
{
    static int32_t h[4]; static int hit, left;
    int32_t v = (int32_t)ram_r32(0x800F9B6Cu), d = v - h[3];
    h[3] = h[2]; h[2] = h[1]; h[1] = h[0]; h[0] = v;
    if (d < 0) d = -d;
    d = d < 0x700000 ? d >> 8 : 0;                /* 256 = 1 m/s em 4 vblanks */
    if (d > 380 && d > hit) { hit = d; left = d > 1500 ? 26 : 14; }
#ifdef DC_LOG
    if (left == 14 || left == 26) logf_("batida %d.%02d m/s vb %u\n", hit >> 8, (hit & 255) * 100 / 256, (unsigned)g_vblank_count);
#endif
    if (left) { int f = 60 + hit / 12; plat_rumble(1, f > 255 ? 255 : f); if (!--left) { hit = 0; plat_rumble(0, 0); } }
    if (g_unlock) { uint32_t f = ram_r16(0x80125F10u); if ((f & 0x1FF8) != 0x1FF8) ram_w16(0x80125F10u, (uint16_t)(f | 0x1FF8)); }
}

static void rumble_step(void)
{
    static uint32_t last; static uint64_t sent;
    uint64_t t = timer_ms_gettime64();
    int s = m_small, l = m_large;
    if (t - m_seen > 400) s = l = 0;              /* o jogo parou de ler o controle (carga) */
    int p = l > 40 ? 1 + (l - 40) * 7 / 216 : 0;
    if (s && p < 3) p = 3;
    if (p > 7) p = 7;
    /* contínuo, motor 1, força nos bits 12-14, frequência nos 16-23: grave no motor grande, agudo no pequeno */
    uint32_t e = p ? 0x00000011u | (uint32_t)p << 12 | (uint32_t)(l > 40 ? 0x10 : 0x20) << 16 : 0;
    if (e == last && (!e || t - sent < 300)) return;
    if (e && last && t - sent < 60) return;
    maple_device_t *d = maple_enum_type(0, MAPLE_FUNC_PURUPURU);
    if (!d) { last = 0; return; }
    if (purupuru_rumble_raw(d, e) == MAPLE_EOK) { last = e; sent = t; }
}

/* ---- compressão: blocos do LZ4 ----------------------------------------------------------------------------------- */
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint8_t *put_len(uint8_t *o, uint32_t n) { for (; n >= 255; n -= 255) *o++ = 255; *o++ = (uint8_t)n; return o; }
static uint32_t lz_pack(const uint8_t *in, uint32_t n, uint8_t *out, uint32_t cap)
{
    static uint32_t tab[4096];
    memset(tab, 0, sizeof tab);
    const uint8_t *ip = in, *anc = in, *end = in + n, *lim = end - 12;
    uint8_t *o = out, *oe = out + cap;
    while (ip < lim) {
        uint32_t v = rd32(ip), h = v * 2654435761u >> 20, r = tab[h];
        tab[h] = (uint32_t)(ip - in) + 1;
        const uint8_t *m = in + r - 1;
        if (!r || ip - m > 65535 || rd32(m) != v) { ip++; continue; }
        uint32_t len = 4, lit = (uint32_t)(ip - anc);
        while (ip + len < end - 5 && ip[len] == m[len]) len++;
        if (o + lit + lit / 255 + len / 255 + 16 > oe) return 0;
        *o++ = (uint8_t)((lit > 14 ? 15 : lit) << 4 | (len - 4 > 14 ? 15 : len - 4));
        if (lit > 14) o = put_len(o, lit - 15);
        memcpy(o, anc, lit); o += lit;
        uint32_t d = (uint32_t)(ip - m);
        *o++ = (uint8_t)d; *o++ = (uint8_t)(d >> 8);
        if (len - 4 > 14) o = put_len(o, len - 4 - 15);
        ip += len; anc = ip;
    }
    uint32_t lit = (uint32_t)(end - anc);
    if (o + lit + lit / 255 + 16 > oe) return 0;
    *o++ = (uint8_t)((lit > 14 ? 15 : lit) << 4);
    if (lit > 14) o = put_len(o, lit - 15);
    memcpy(o, anc, lit); o += lit;
    return (uint32_t)(o - out);
}
static int lz_unpack(const uint8_t *ip, uint32_t n, uint8_t *out, uint32_t cap)
{
    const uint8_t *e = ip + n; uint8_t *o = out, *oe = out + cap;
    while (ip < e) {
        uint32_t t = *ip++, lit = t >> 4, len = (t & 15) + 4;
        if (lit == 15) { uint8_t b; do { if (ip >= e) return 0; b = *ip++; lit += b; } while (b == 255); }
        if (ip + lit > e || o + lit > oe) return 0;
        memcpy(o, ip, lit); o += lit; ip += lit;
        if (ip >= e) break;
        if (ip + 2 > e) return 0;
        uint32_t d = ip[0] | ip[1] << 8; ip += 2;
        if (len == 19) { uint8_t b; do { if (ip >= e) return 0; b = *ip++; len += b; } while (b == 255); }
        if (!d || d > (uint32_t)(o - out) || o + len > oe) return 0;
        for (const uint8_t *m = o - d; len; len--) *o++ = *m++;
    }
    return o == oe;
}

/* ---- save ------------------------------------------------------------------------------------------------------- */
#define FNAME "NFS3_DC.SAV"
#define PACK_MAX (48 * 1024)
static mutex_t s_io = MUTEX_INITIALIZER;
static volatile int s_dirty, s_present, s_loaded;
static volatile uint64_t s_wr;
static char s_path[32];                           /* arquivo na VMU escolhida */
static maple_device_t *s_dev;

static int vmu_scan(void)                         /* a VMU que já tem o save; senão a primeira com espaço */
{
    maple_device_t *d; char p[32];
    s_dev = 0;
    for (int i = 0; (d = maple_enum_type(i, MAPLE_FUNC_MEMCARD)); i++) {
        sprintf(p, "/vmu/%c%d/" FNAME, 'a' + d->port, d->unit);
        file_t f = fs_open(p, O_RDONLY);
        if (f != FILEHND_INVALID) { fs_close(f); s_dev = d; strcpy(s_path, p); return 2; }
    }
    for (int i = 0; (d = maple_enum_type(i, MAPLE_FUNC_MEMCARD)); i++)
        if (vmufs_free_blocks(d) >= 24) {
            s_dev = d; sprintf(s_path, "/vmu/%c%d/" FNAME, 'a' + d->port, d->unit); return 1;
        }
    return 0;
}

static int vmu_read(uint8_t *card)
{
    int ok = 0;
    uint8_t *b = malloc(PACK_MAX);
    file_t f = b ? fs_open(s_path, O_RDONLY) : FILEHND_INVALID;
    if (f != FILEHND_INVALID) {
        ssize_t n = fs_read(f, b, PACK_MAX);
        fs_close(f);
        uint32_t len = n > 8 ? rd32(b + 4) : 0;
        if (n > 8 && !memcmp(b, "N3S1", 4) && len <= (uint32_t)n - 8) {
            uint8_t *t = malloc(SAVEDATA_CARD_SIZE);
            if (t && lz_unpack(b + 8, len, t, SAVEDATA_CARD_SIZE)) { memcpy(card, t, SAVEDATA_CARD_SIZE); ok = 1; }
            free(t);
        }
        logf_("vmu: %s %s (%d bytes)\n", s_path, ok ? "lido" : "INVALIDO", (int)n);
    }
    free(b);
    return ok;
}

static void vmu_write(const uint8_t *card)
{
    vmu_pkg_t pkg;
    memset(&pkg, 0, sizeof pkg);
    uint8_t *b = malloc(PACK_MAX);
    uint32_t n = b ? lz_pack(card, SAVEDATA_CARD_SIZE, b + 8, PACK_MAX - 8) : 0;
    int ok = 0;
    if (n) {
        memcpy(b, "N3S1", 4); memcpy(b + 4, &n, 4);
        strcpy(pkg.desc_short, "NFS III"); strcpy(pkg.desc_long, "Need for Speed III save"); strcpy(pkg.app_id, "NFS3_DC");
        pkg.icon_cnt = 1; pkg.eyecatch_type = VMUPKG_EC_NONE;
        memcpy(pkg.icon_pal, k_vmu_icon_pal, sizeof pkg.icon_pal);
        pkg.icon_data = (uint8_t *)k_vmu_icon_data;
        pkg.data_len = (int)n + 8; pkg.data = b;
        file_t f = fs_open(s_path, O_WRONLY | O_TRUNC);
        if (f != FILEHND_INVALID) {
            ok = fs_vmu_set_header(f, &pkg) == 0 && fs_write(f, b, n + 8) == (ssize_t)(n + 8);
            if (fs_close(f) != 0) ok = 0;
        }
    }
    free(b);
    logf_("vmu: %s %s (%u bytes)\n", s_path, ok ? "gravado" : "FALHOU", (unsigned)n + 8);
}

#if defined(DC_FLAGS) && (DC_FLAGS & 512)
int savedata_present(void) { return 1; }
#else
int savedata_present(void) { return s_present; }
#endif
void savedata_written(void) { s_wr = timer_ms_gettime64(); s_dirty = 1; }
void savedata_tick(const uint8_t *c) { (void)c; }
int savedata_load(uint8_t *card)
{
    mutex_lock(&s_io);
#if defined(DC_FLAGS) && (DC_FLAGS & 512)
    mutex_unlock(&s_io); return 0;               /* testes: sem VMU, tempos sempre iguais */
#endif
    int r = vmu_scan(), ok = r == 2 && vmu_read(card);
    s_present = r != 0; s_loaded = 1;
    mutex_unlock(&s_io);
    return ok;
}

/* ---- reset: A+B+X+Y+Start ---------------------------------------------------------------------------------------- */
void dc_reset_poll(void)                          /* chamada a cada 200 ms (dc_crash.cpp) */
{
    const uint32_t K = CONT_START | CONT_A | CONT_B | CONT_X | CONT_Y;
    maple_device_t *d = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    cont_state_t *s = d ? (cont_state_t *)maple_dev_status(d) : 0;
    if (!s || (s->buttons & K) != K) return;
    for (int i = 0; i < 100 && s_dirty; i++) thd_sleep(50);
    mutex_lock(&s_io);
    irq_disable();
    spu_disable();
    *(volatile uint32_t *)0xA05F6890u = 0x7611u;
    for (volatile int i = 0; i < 2000000; i++) {}
    ((void (*)(void))0xA0000000u)();
}

/* ---- thread de serviço --------------------------------------------------------------------------------------------- */
static void *sys_thread(void *a)
{
    (void)a;
    for (uint32_t k = 0;; k++) {
        thd_sleep(20);
        rumble_step();
        if (k % 25) continue;
        if (k % 100 == 0) {
            maple_device_t *d;
            for (int i = 0; (d = maple_enum_type(i, MAPLE_FUNC_LCD)); i++) vmu_draw_lcd(d, k_vmu_lcd);
        }
        if (!s_loaded) continue;
        if (k % 100 == 0 && (!s_present || !s_dev || !s_dev->valid)) {      /* VMU trocada ou posta depois */
            maple_device_t *d = maple_enum_type(0, MAPLE_FUNC_MEMCARD);
            if (!d) s_present = 0;
            else {
                mutex_lock(&s_io);
                int r = vmu_scan();
                if (r == 2 && !s_dirty) vmu_read(card_image());
                s_present = r != 0;
                mutex_unlock(&s_io);
            }
        }
        if (s_dirty && s_present && timer_ms_gettime64() - s_wr > 800) {
            mutex_lock(&s_io);
            s_dirty = 0;
            vmu_write(card_image());
            mutex_unlock(&s_io);
        }
    }
    return 0;
}

void dcsys_init(void)
{
    kthread_attr_t at = {.create_detached = 1, .stack_size = 16 * 1024, .prio = PRIO_DEFAULT, .label = "sistema"};
    thd_create_ex(&at, sys_thread, 0);
}
