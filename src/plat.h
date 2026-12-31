/* O que muda entre o Dreamcast e a versão de PC usada para diagnóstico. */
#pragma once
#include <stdint.h>

int plat_pak_open(const char *name);                          /* abre o NFS3.PAK; -1 se falhar */
int plat_pak_read(uint32_t off, void *dst, uint32_t n);       /* 1 = ok; com leitura antecipada em thread */
void plat_pad_init(void);
/* botões do PS1, ativos em 1: lo = select l3 r3 start up right down left, hi = l2 r2 l1 r1 tri circ cross sq */
int plat_pad_present(int port);
void plat_pad_read(int port, uint8_t *lo, uint8_t *hi, uint8_t *lx, uint8_t *ly);
void plat_rumble(int small, int large);
void plat_audio_init(void);
void plat_vblank(void);                                       /* a cada vblank do PS1, na thread do jogo */

/* spu.c: mistura em software, 22050 Hz estéreo */
void psx_spu_mix(int16_t *out, int frames);
void psx_spu_mix_xa(int16_t *out, int frames);

/* vídeo: render_sw.c (PC, rasterizador em software) ou pvr.c (Dreamcast) */
void rdr_init(void);
void rdr_poly(const uint32_t *w);
void rdr_rect(const uint32_t *w);
void rdr_line(int x0, int y0, uint32_t c0, int x1, int y1, uint32_t c1, int semi);
int rdr_fill(int x, int y, int w, int h, uint16_t col);       /* sempre depois de gravar na g_vram */
void rdr_written(int x, int y, int w, int h);                 /* a CPU gravou nessa área da g_vram */
void rdr_readback(int x, int y, int w, int h);                /* o jogo vai ler: trazer a imagem para a g_vram */
void rdr_copy(int sx, int sy, int dx, int dy, int w, int h);
void rdr_flip(void);                                          /* mudou o endereço da tela (GP1 05) */
void rdr_list_done(void);                                     /* terminou uma lista de desenho (DMA2) */
void rdr_vblank(int x, int y, int w, int h, int off, int rgb24);
