#pragma once
#include <stdint.h>
void str_init(void);
/* data: quadro montado (cabeçalho de 8 bytes + fluxo); mb: (w/16)*(h/16)*384 bytes, por linhas. 0 = quadro inválido */
int str_frame(const uint8_t *data, uint32_t size, uint8_t *mb, int w, int h);
