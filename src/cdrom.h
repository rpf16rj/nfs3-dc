#pragma once
#include <stdint.h>

void pcd_init(void);
void pcd_tick(void);
uint32_t pcd_read(uint32_t reg);
void pcd_write(uint32_t reg, uint32_t v);
void pcd_dma(uint32_t madr, uint32_t words);
int pcd_read_data(uint32_t lba, uint32_t count, uint8_t *dst);   /* 2048-byte data sectors from the pack */
