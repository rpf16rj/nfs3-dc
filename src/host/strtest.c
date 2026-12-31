/* teste do strdec no PC: strtest <disco 2352> <lba> <quadros> <saída.ppm a cada n> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../strdec.h"
int main(int c, char **v)
{
    FILE *f = fopen(v[1], "rb"); int lba = atoi(v[2]), nf = atoi(v[3]), every = atoi(v[4]), ok = 0, bad = 0;
    static uint8_t s[2352], fr[65536], mb[16 * 15 * 384]; str_init();
    for (int i = 0; ok + bad < nf; i++) {
        fseek(f, (long)(lba + i) * 2352, 0); if (fread(s, 1, 2352, f) != 2352) break;
        uint8_t *d = s + 24; if (s[18] & 4 || d[0] != 0x60 || d[1] != 1) continue;
        int k = d[4] | d[5] << 8, n = d[6] | d[7] << 8, w = d[16] | d[17] << 8, h = d[18] | d[19] << 8, no = d[8] | d[9] << 8;
        memcpy(fr + k * 2016, d + 32, 2016);
        if (k != n - 1) continue;
        if (str_frame(fr, n * 2016, mb, w, h)) ok++; else { bad++; if (bad < 6) printf("quadro %d ruim\n", no); }
        if (no % every == 0 && no) {
            char p[64]; sprintf(p, "f%05d.ppm", no); FILE *o = fopen(p, "wb"); fprintf(o, "P6 %d %d 255\n", w, h);
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                uint8_t *m = mb + ((y >> 4) * (w >> 4) + (x >> 4)) * 384; int cx = (x & 15) >> 1, cy = (y & 15) >> 1;
                float U = m[cy * 8 + cx] - 128.f, V = m[64 + cy * 8 + cx] - 128.f, Y = m[128 + 64 * (((y >> 3) & 1) * 2 + ((x >> 3) & 1)) + (y & 7) * 8 + (x & 7)];
                float q[3] = {Y + 1.402f * V, Y - .3437f * U - .7143f * V, Y + 1.772f * U};
                for (int j = 0; j < 3; j++) fputc(q[j] < 0 ? 0 : q[j] > 255 ? 255 : (int)q[j], o);
            }
            fclose(o);
        }
    }
    printf("%d bons, %d ruins\n", ok, bad); return 0;
}
