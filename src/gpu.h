#pragma once
#include <stdint.h>
void gpu_init(void);
void gpu_gp0(uint32_t v);
void gpu_packet(const uint32_t *w, uint32_t n);
void gpu_gp1(uint32_t v);
uint32_t gpu_read(void);
uint32_t gpu_status(void);
void gpu_present(void);
void gpu_walk(uint32_t madr);
void gpu_display(int *x, int *y, int *w, int *h);
extern uint16_t g_vram[1024 * 512];   /* cópia da VRAM do PS1 em RAM, 16 bpp */
extern uint32_t g_prims;
