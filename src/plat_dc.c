/* Camada do KallistiOS: início, tempo, registro, leitura do pacote no disco, controle e som. */
#include <kos.h>
#include <unistd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dc/maple/controller.h>
#include "rt.h"
#include "plat.h"
#include "savedata.h"
#include "gpu.h"
#include "dc_menu.h"
#include "pgxp.h"

KOS_INIT_FLAGS(INIT_DEFAULT);
void game_main(void);

uint64_t now_us(void) { return timer_us_gettime64(); }

#ifdef DC_LOG
void logf_(const char *f, ...)
{
    static mutex_t m = MUTEX_INITIALIZER;
    static char b[700];
    va_list a;
#ifdef DC_HITCH                                     /* a serial é lenta: só o que mede engasgo */
    if (f[0] != '[' || f[1] == 'S') return;
#endif
    mutex_lock(&m);
    va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
    dbgio_write_str(b);
    mutex_unlock(&m);
}
#else
void logf_(const char *f, ...) { (void)f; }
#endif

void fatal(PsxCpu *c, const char *f, ...)
{
    char b[400];
    va_list a;
    va_start(a, f); int n = vsnprintf(b, sizeof b - 200, f, a); va_end(a);
    if (c) snprintf(b + n, sizeof b - n, "\nra %08x sp %08x v0 %08x a0 %08x", (unsigned)c->r[31], (unsigned)c->r[29], (unsigned)c->r[2], (unsigned)c->r[4]);
    dbgio_write_str("FATAL: "); dbgio_write_str(b); dbgio_write_str("\n");
    pvr_shutdown();
    vid_set_mode(DM_640x480, PM_RGB565); vid_clear(0, 0, 64);
    extern void dc_crash_text(const char *);
    dc_crash_text(b);
    for (;;) thd_sleep(1000);
}

/* ---- NFS3.PAK: blocos de 64 KB em cache; a thread do disco lê adiante ---------------------------------------- */
#define BLK 0x10000
#define NBLK 48                                   /* 3 MB: sobravam 5,5 MB de RAM */
static uint8_t s_blk_data[NBLK + 1][BLK] __attribute__((aligned(32)));
static uint8_t *s_blk[NBLK], *s_staging;
static int s_blk_no[NBLK];                        /* bloco do arquivo, -1 vazio */
static mutex_t s_cache = MUTEX_INITIALIZER;
static uint32_t s_blk_use[NBLK], s_use;
static file_t s_fd = -1;
static uint32_t s_size;
static mutex_t s_io = MUTEX_INITIALIZER;
static semaphore_t s_want = SEM_INITIALIZER(0);
static int s_ahead = -1, s_needed = -1, s_loading = -1, s_failed = -1; /* sob s_cache */
uint32_t g_st_cdmiss, g_st_cdus;
uint32_t g_trace_disk_us, g_trace_disk_reads, g_trace_cdwait_us, g_trace_cdread_us;
static uint64_t s_wait_t0; static int s_wait_no = -1;

static int blk_find(int no) { for (int i = 0; i < NBLK; i++) if (s_blk_no[i] == no) return i; return -1; }

/* s_io serializa o leitor do disco; s_cache só protege operações em RAM. */
static int blk_load(int no)
{
    mutex_lock(&s_cache);
    int found = blk_find(no);
    mutex_unlock(&s_cache);
    if (found >= 0) return 1;
    uint32_t off = (uint32_t)no * BLK, n = s_size - off < BLK ? s_size - off : BLK;
    for (int tries = 0; tries < 5; tries++) {
        fs_seek(s_fd, (off_t)off, SEEK_SET);
        if (fs_read(s_fd, s_staging, (n + 2047) & ~2047u) < (ssize_t)n) continue;
        if (n < BLK) memset(s_staging + n, 0, BLK - n);
        mutex_lock(&s_cache);
        int i = 0;
        for (int k = 1; k < NBLK; k++) if (s_blk_use[k] < s_blk_use[i]) i = k;
        uint8_t *previous = s_blk[i];
        s_blk[i] = s_staging;
        s_staging = previous;
        s_blk_use[i] = ++s_use;
        s_blk_no[i] = no;
        mutex_unlock(&s_cache);
        return 1;
    }
    return 0;
}

extern uint32_t g_vblank_count;
static void *cd_thread(void *a)
{
    (void)a;
    for (;;) {
        sem_wait(&s_want);
        mutex_lock(&s_io);
        mutex_lock(&s_cache);
        int no = s_needed >= 0 ? s_needed : s_ahead;
        if (s_needed >= 0) s_needed = -1;
        if (no == s_ahead) s_ahead = -1;
        s_loading = no;
        mutex_unlock(&s_cache);
        uint64_t start = timer_us_gettime64();
#ifdef DC_CDLAT                                    /* imita um leitor lento */
        if (g_vblank_count > 1500) thd_sleep(DC_CDLAT);
#endif
        int loaded = no >= 0 && (uint32_t)no * BLK < s_size && blk_load(no);
        mutex_lock(&s_cache);
        if (no >= 0 && !loaded) s_failed = no;
        s_loading = -1;
        mutex_unlock(&s_cache);
        mutex_unlock(&s_io);
        uint32_t elapsed = (uint32_t)(timer_us_gettime64() - start);
        if (no >= 0) g_trace_cdread_us += elapsed;
        if (no >= 0 && elapsed >= 8000)
            logf_("[DISC] vb=%u off=%u us=%u ok=%d\n", g_vblank_count, (unsigned)no * BLK, elapsed, loaded);
    }
    return 0;
}

int plat_pak_open(const char *name)
{
    char p[64];
    snprintf(p, sizeof p, "/cd/%s", name);
    s_fd = fs_open(p, O_RDONLY);
    if (s_fd < 0) return -1;
    s_size = (uint32_t)fs_total(s_fd);
    for (int i = 0; i < NBLK; i++) {
        s_blk_no[i] = -1;
        s_blk[i] = s_blk_data[i];
    }
    s_staging = s_blk_data[NBLK];
    logf_("[RAM] %u KB livres\n", (unsigned)((0x8D000000u - (uint32_t)sbrk(0)) >> 10));
    thd_create(1, cd_thread, 0);
    return 0;
}

void plat_pak_begin_read(void)
{
    mutex_lock(&s_cache);
    s_failed = -1;
    mutex_unlock(&s_cache);
}

/* Um setor inteiro precisa estar pronto antes de a controladora virtual
   receber seus bytes. Primeiro confira os blocos e depois copie sob o
   mesmo lock, para evitar uma falta de cache entre a consulta e a cópia. */
int plat_pak_try_read(uint32_t off, void *dst, uint32_t n)
{
    if (!n) return 1;
    int first = (int)(off / BLK), last = (int)((off + n - 1) / BLK);
    mutex_lock(&s_cache);
    for (int no = first; no <= last && (uint32_t)no * BLK < s_size; no++) {
        if (blk_find(no) >= 0) continue;
        int failed = s_failed == no;
        int request = !failed && s_needed != no && s_loading != no;
        if (request) s_needed = no;
        mutex_unlock(&s_cache);
        if (s_wait_no < 0) { s_wait_no = no; s_wait_t0 = timer_us_gettime64(); }
        if (request) sem_signal(&s_want);
        return failed ? 0 : -1;
    }
    if (s_wait_no >= 0) {
        extern uint32_t g_vblank_count;
        uint32_t us = (uint32_t)(timer_us_gettime64() - s_wait_t0);
        g_trace_cdwait_us += us;
        logf_("[ESPERA] vb=%u off=%u us=%u\n", (unsigned)g_vblank_count, (unsigned)s_wait_no * BLK, (unsigned)us);
        s_wait_no = -1;
    }
    uint8_t *d = dst;
    for (int no = first; n; no++) {
        if (off >= s_size) { memset(d, 0, n); break; }
        uint32_t pos = off % BLK, length = BLK - pos;
        if (length > n) length = n;
        int i = blk_find(no);
        s_blk_use[i] = ++s_use;
        memcpy(d, s_blk[i] + pos, length);
        d += length; off += length; n -= length;
    }
    /* Dê ao próximo bloco tempo suficiente sem disputar com uma demanda. */
    int next = last + 1;
    int request = off % BLK >= BLK / 8 && (uint32_t)next * BLK < s_size &&
        s_ahead != next && s_loading != next && blk_find(next) < 0;
    if (request) s_ahead = next;
    mutex_unlock(&s_cache);
    if (request) sem_signal(&s_want);
    return 1;
}

int plat_pak_read(uint32_t off, void *dst, uint32_t n)
{
    static uint32_t last_end;
    uint8_t *d = dst;
    while (n) {
        int no = (int)(off / BLK);
        uint32_t o = off % BLK, m = BLK - o < n ? BLK - o : n;
        if (off >= s_size) { memset(d, 0, n); return 1; }
        mutex_lock(&s_cache);
        int i = blk_find(no);
        if (i < 0) {
            mutex_unlock(&s_cache);
            uint64_t t0 = timer_us_gettime64();
            mutex_lock(&s_io);
            int loaded = blk_load(no);
            mutex_lock(&s_cache);
            i = blk_find(no);
            mutex_unlock(&s_io);
            uint32_t elapsed = (uint32_t)(timer_us_gettime64() - t0);
            g_st_cdmiss++; g_st_cdus += elapsed;
            g_trace_disk_us += elapsed;
            g_trace_disk_reads++;
            if (!loaded || i < 0) { mutex_unlock(&s_cache); return 0; }
        }
        s_blk_use[i] = ++s_use;
        memcpy(d, s_blk[i] + o, m);
        /* A segunda leitura consecutiva já dá tempo ao CD de preparar o bloco
           seguinte. Leituras isoladas só antecipam perto do fim do bloco. */
        int prefetch = (off == last_end || o + m >= BLK * 3 / 4)
            && (uint32_t)(no + 1) * BLK < s_size
            && s_ahead != no + 1 && s_loading != no + 1 && blk_find(no + 1) < 0;
        if (prefetch) s_ahead = no + 1;
        mutex_unlock(&s_cache);
        if (prefetch) sem_signal(&s_want);
        d += m; off += m; n -= m;
        last_end = off;
    }
    return 1;
}

/* ---- controle ------------------------------------------------------------------------------------------------- */
int g_trig_shift;                                 /* escolhido no menu inicial */
void plat_pad_init(void) {}
int plat_pad_present(int port) { return maple_enum_type(port, MAPLE_FUNC_CONTROLLER) != 0; }
void plat_pad_read(int port, uint8_t *lo, uint8_t *hi, uint8_t *lx, uint8_t *ly)
{
    *lo = *hi = 0; *lx = *ly = 0x80;
    maple_device_t *dev = maple_enum_type(port, MAPLE_FUNC_CONTROLLER);
    cont_state_t *s = dev ? (cont_state_t *)maple_dev_status(dev) : 0;
    if (!s) return;
    uint32_t b = s->buttons;
    if (b & CONT_START) *lo |= 0x08;
    if (b & CONT_DPAD_UP) *lo |= 0x10;
    if (b & CONT_DPAD_RIGHT) *lo |= 0x20;
    if (b & CONT_DPAD_DOWN) *lo |= 0x40;
    if (b & CONT_DPAD_LEFT) *lo |= 0x80;
    if (b & CONT_A) *hi |= 0x40;
    if (b & CONT_B) *hi |= 0x20;
    if (b & CONT_X) *hi |= 0x80;
    if (b & CONT_Y) *hi |= 0x10;
    /* gatilhos: direito acelera e esquerdo freia; ou, com câmbio manual, trocam a marcha (R1 sobe, R2 desce) */
    if (s->rtrig > 60) *hi |= g_trig_shift ? 0x08 : 0x40;
    if (s->ltrig > 60) *hi |= g_trig_shift ? 0x02 : 0x80;
    if (b & CONT_DPAD_DOWN) *hi |= (b & CONT_Y) ? 0x04 : 0x01;           /* olhar para trás; com Y, recolocar o carro */
    if ((b & CONT_DPAD_DOWN) && (b & CONT_Y)) *hi &= ~0x10;
    int ax = s->joyx, ay = s->joyy;
    ax = ax > 12 ? ax - 12 : ax < -12 ? ax + 12 : 0;
    ay = ay > 12 ? ay - 12 : ay < -12 ? ay + 12 : 0;
    ax = 128 + ax * 127 / 104; ay = 128 + ay * 127 / 104;
    if (b & CONT_DPAD_LEFT) ax = 0;               /* o jogo só dirige pelo analógico */
    if (b & CONT_DPAD_RIGHT) ax = 255;
    *lx = (uint8_t)(ax < 0 ? 0 : ax > 255 ? 255 : ax); *ly = (uint8_t)(ay < 0 ? 0 : ay > 255 ? 255 : ay);
}

kthread_t *g_game_thd;
kthread_t *dc_dbg_active_kthd(void) { return g_game_thd; }   /* dc_crash.cpp */

/* ---- início ---------------------------------------------------------------------------------------------------- */
extern uint32_t g_st_prims[3], g_st_conv, g_st_convb, g_st_evict, g_st_scenes, g_st_wait_us, g_st_drop, g_vs_n;
extern float g_st_zmax;
extern uint32_t vm_available(void);
extern uint32_t g_st_bands, g_st_persp, g_st_sndus, g_st_kon, g_st_sirq, g_st_xaund;
extern uint64_t g_vs_work, g_gpu_us;
#ifdef DC_PROF
/* perfilador por amostragem: 997 vezes por segundo guarda onde a CPU estava; tools/prof.py soma por função */
#define SLOTS 8192
#ifndef PROF_T
#define PROF_T 7
#endif
static uint32_t pk[SLOTS], pn[SLOTS]; static volatile uint32_t p_total;
static void prof_isr(irq_t s, irq_context_t *c, void *d)
{
    (void)s; (void)d;
    timer_clear(TMU1);
    uint32_t k = (c->pc >> 4) | 1u, h = (k * 2654435761u) >> 19;
    for (unsigned i = 0; i < 32; i++) {
        uint32_t j = (h + i) & (SLOTS - 1);
        if (pk[j] == k || !pk[j]) { pk[j] = k; pn[j]++; p_total++; return; }
    }
}
static void prof_dump(void)
{
    timer_stop(TMU1);
    extern uint32_t g_gte_count[64];
    for (int i = 0; i < 64; i++) if (g_gte_count[i]) logf_("gte lento %02x: %u\n", i, (unsigned)g_gte_count[i]);
    logf_("[PROF] %u samples\n", (unsigned)p_total);
    for (int n = 0; n < 1200; n++) {
        int b = 0;
        for (int j = 1; j < SLOTS; j++) if (pn[j] > pn[b]) b = j;
        if (!pn[b]) break;
        logf_(n % 10 ? " %08x:%u" : "\n[PROF] %08x:%u", (unsigned)((pk[b] & ~1u) << 4), (unsigned)pn[b]);
        pn[b] = 0;
    }
    logf_("\n");
    memset(pk, 0, sizeof pk); memset(pn, 0, sizeof pn); p_total = 0;
    timer_start(TMU1);
}
#endif
static void *stat_thread(void *a)
{
    (void)a;
    uint32_t sc = 0; uint64_t gu = 0, vw = 0, idle0 = 0; uint32_t vn = 0;
    extern int g_cur_overlay;
#ifdef DC_PROF
    irq_set_handler(EXC_TMU1_TUNI1, prof_isr, 0); timer_prime(TMU1, 997, 1); timer_start(TMU1);
#endif
    for (int sec = 0;; sec += 2) {
        thd_sleep(2000);
#ifdef DC_PROF
        static int prv;                           /* zera quando a corrida começa; imprime 10 s depois */
        if (g_vblank_count > DC_PROF && !prv) { prv = 1; memset(pk, 0, sizeof pk); memset(pn, 0, sizeof pn); p_total = 0; }
        else if (prv && ++prv == PROF_T) prof_dump();
#endif
        kthread_t *it = thd_get_idle();
        uint64_t idle = thd_get_cpu_time(it);
        uint32_t n = g_st_scenes - sc; sc = g_st_scenes;
        uint32_t f = g_vs_n - vn; vn = g_vs_n;
        logf_("[STAT] vb %u ovl %d fps %u.%u trab %u us gpu %u us ocioso %u%% | persp %u (%u) zmax %u | op %u pt %u tr %u /q | tex %u %uKB desp %u falta %u livre %uKB | pvr %u ms cd %u/%u ms som %u ms kon %u irq9 %u xa %u\n",
              (unsigned)g_vblank_count, g_cur_overlay, (unsigned)n / 2, (unsigned)(n % 2) * 5, (unsigned)(f ? (g_vs_work - vw) / f : 0),
              (unsigned)(n ? (g_gpu_us - gu) / n : 0), (unsigned)((idle - idle0) / 20000000ull), n ? (unsigned)(g_st_persp / n) : 0, n ? (unsigned)(g_st_bands / n) : 0, (unsigned)g_st_zmax, n ? (unsigned)(g_st_prims[0] / n) : 0,
              n ? (unsigned)(g_st_prims[1] / n) : 0, n ? (unsigned)(g_st_prims[2] / n) : 0, (unsigned)g_st_conv, (unsigned)(g_st_convb >> 10),
              (unsigned)g_st_evict, (unsigned)g_st_drop, (unsigned)(vm_available() >> 10), (unsigned)(g_st_wait_us / 1000),
              (unsigned)g_st_cdmiss, (unsigned)(g_st_cdus / 1000), (unsigned)(g_st_sndus / 1000), (unsigned)g_st_kon, (unsigned)g_st_sirq, (unsigned)g_st_xaund);
        gu = g_gpu_us; vw = g_vs_work; idle0 = idle;
        g_st_prims[0] = g_st_prims[1] = g_st_prims[2] = g_st_conv = g_st_convb = g_st_evict = g_st_drop = 0;
        g_st_persp = g_st_bands = 0; g_st_zmax = 0; g_st_wait_us = g_st_cdmiss = g_st_cdus = g_st_sndus = g_st_kon = g_st_sirq = g_st_xaund = 0;
    }
    return 0;
}

static void *game_thread(void *a) { (void)a; __builtin_sh_set_fpscr((__builtin_sh_get_fpscr() | 0x40000) & ~0xF80u); game_main(); return 0; }

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    vid_set_mode(DM_640x480, PM_RGB565);
    dbgio_dev_select("scif");
    extern void dc_crash_install(void), dcsys_init(void);
    dc_crash_install();
    dcsys_init();
    extern int g_smooth, g_unlock, g_diag;
    uint32_t fl = 0;
#ifdef DC_FLAGS                                   /* testes: sem o menu */
    fl = DC_FLAGS; g_unlock = fl >> 8 & 1;
#else
    static const dc_menu_item it[] = {{"GATILHOS TROCAM MARCHA", 1}, {"TEXTURAS SEM FILTRO (PS1)", 2}, {"GEOMETRIA SEM CORRECAO (PS1)", 4}, {"MOSTRAR TRAVADAS (TESTE)", 8}};
    g_unlock = dc_menu_run("NEED FOR SPEED III: HOT PURSUIT", it, 4, &fl);
#endif
    g_trig_shift = fl & 1; g_smooth = !(fl & 2); g_pgfix = !(fl & 4); g_diag = fl >> 3 & 1;
    kthread_attr_t at = {.create_detached = 0, .stack_size = 512 * 1024, .prio = PRIO_DEFAULT, .label = "jogo"};
#ifdef DC_LOG
    thd_create(1, stat_thread, 0);
#endif
    g_game_thd = thd_create_ex(&at, game_thread, 0);
    thd_join(g_game_thd, 0);
    return 0;
}
