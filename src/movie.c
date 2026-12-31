/* Filmes (STR) sem emular o MDEC nem a VRAM do PS1: lê os setores no ritmo do relógio, manda o som para o XA e
 * entrega os macroblocos ao conversor YUV do PowerVR. Entra no lugar da rotina 8003E630 (tools/split_gen.py). */
#include <kos.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#include "strdec.h"
#include "plat.h"

const uint8_t *cd_raw_sector(uint32_t lba);       /* cdrom.c */
int sio_buttons(void);                            /* sio.c: botões do PS1, ativos em 1 */
void psx_spu_xa_sector(const uint8_t *sec);
extern int g_xa_force;                            /* aica.c: volume cheio, sem olhar os registradores */
int rdr_movie_frame(const uint8_t *mb, int w, int h);

int rt_movie(PsxCpu *c)
{
    static const struct { char n[10]; uint32_t lba; } T[] = {
        {"DEMO1AV", 178386}, {"DEMO2AV", 183206}, {"DEMO3AV", 188146}, {"NLOGVA", 193196}, {"TITLEAV", 195406}};
    uint32_t idx = c->r[4] & 0xFF, p = ram_r32(0x80045D34u + idx * 4), lba = 0;
    char nm[16];
    for (int i = 0; i < 16; i++) nm[i] = (char)ram_r8(p + i);
    nm[15] = 0;
    for (int i = 0; i < 5; i++) if (!strcmp(nm, T[i].n)) lba = T[i].lba;
    int any = ram_r8(0x80045D62u);
    uint8_t *fb = lba ? malloc(16 * 2016) : 0, *mb = fb ? memalign(32, 256 * 240 * 3 / 2) : 0;
    if (!mb) { logf_("filme %u '%s': rotina original\n", (unsigned)idx, nm); free(fb); return 0; }
    static int init;
    if (!init) { init = 1; str_init(); }
    logf_("filme %s no setor %u\n", nm, (unsigned)lba);
    uint64_t t0 = now_us(), dec = 0;
    int ret = 0, shown = 0, late = 0, held = 1, last = 0, w = 0, h = 0;
    uint32_t cur = ~0u, got = 0, need = 0, size = 0;
    g_xa_force = 1;
    for (uint32_t n = 0; !last; n++) {
        const uint8_t *s = cd_raw_sector(lba + n);
        if (!s) break;
        if (s[18] & 4) psx_spu_xa_sector(s);
        else {
            const uint8_t *d = s + 24;
            const uint16_t *q = (const uint16_t *)d;
            if (q[0] == 0x0160 && q[1] == 0x8001 && q[3] <= 16 && q[2] < q[3]) {
                uint32_t f = ((const uint32_t *)d)[2];
                if (f != cur) { cur = f; got = 0; need = q[3]; size = ((const uint32_t *)d)[3]; w = q[8]; h = q[9]; }
                memcpy(fb + q[2] * 2016, d + 32, 2016);
                if (++got == need && w == 256 && h <= 240) {
                    uint64_t a = now_us();
                    if (a > t0 + (uint64_t)(n + 15) * 6667) late++;      /* mais de um quadro atrasado: só o som */
                    else if (str_frame(fb, size, mb, w, h)) {
                        dec += now_us() - a;
                        rdr_movie_frame(mb, w, h); shown++;
                    }
                }
            }
        }
        if (s[18] & 0x80) last = 1;                                      /* fim do arquivo */
        do {
            rt_poll(c);
            if (n % 5 == 0) {
                int b = sio_buttons();
                if (!(b & (any ? 0xFFFF : 8))) held = 0;
                else if (!held) { ret = 1; last = 1; }
            }
            if (now_us() + 1500 < t0 + (uint64_t)n * 6667) thd_sleep(1);
        } while (!last && now_us() < t0 + (uint64_t)n * 6667);
    }
    logf_("filme: %d quadros, %d pulados, %u us por quadro, saida %d\n", shown, late, (unsigned)(shown ? dec / shown : 0), ret);
    g_xa_force = 0;
    memset(mb, 128, 256 * 240 * 3 / 2);                                  /* termina em preto */
    for (int i = 0; i < 240; i++) memset(mb + i * 384 + 128, 0, 256);
    rdr_movie_frame(mb, 256, 240);
    free(mb); free(fb);
    c->r[2] = (uint32_t)ret;
    return 1;
}
