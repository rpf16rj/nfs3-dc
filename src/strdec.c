/* Decodificador dos quadros STR versão 2 (vídeo dos filmes do PS1) -> macroblocos YUV 4:2:0 em faixa cheia.
 *
 * O mesmo trabalho que o jogo faz no PS1 em duas etapas (códigos de tamanho variável na CPU, IDCT e cor no MDEC).
 * Cada macrobloco sai com 384 bytes na ordem do conversor YUV do PVR: U 8x8, V 8x8, Y0 Y1 Y2 Y3. */
#include <string.h>
#include <math.h>
#include "strdec.h"

static const char VLC[] =                         /* tabela B.14 do MPEG-1: código, corrida, nível */
"11 0 1,011 1 1,0100 0 2,0101 2 1,00101 0 3,00111 3 1,00110 4 1,000110 1 2,000111 5 1,000101 6 1,000100 7 1,"
"0000110 0 4,0000100 2 2,0000111 8 1,0000101 9 1,00100110 0 5,00100001 0 6,00100101 1 3,00100100 3 2,00100111 10 1,"
"00100011 11 1,00100010 12 1,00100000 13 1,0000001010 0 7,0000001100 1 4,0000001011 2 3,0000001111 4 2,0000001001 5 2,"
"0000001110 14 1,0000001101 15 1,0000001000 16 1,000000011101 0 8,000000011000 0 9,000000010011 0 10,000000010000 0 11,"
"000000011011 1 5,000000010100 2 4,000000011100 3 3,000000010010 4 3,000000011110 6 2,000000010101 7 2,000000010001 8 2,"
"000000011111 17 1,000000011010 18 1,000000011001 19 1,000000010111 20 1,000000010110 21 1,0000000011010 0 12,"
"0000000011001 0 13,0000000011000 0 14,0000000010111 0 15,0000000010110 1 6,0000000010101 1 7,0000000010100 2 5,"
"0000000010011 3 4,0000000010010 5 3,0000000010001 9 2,0000000010000 10 2,0000000011111 22 1,0000000011110 23 1,"
"0000000011101 24 1,0000000011100 25 1,0000000011011 26 1,";
static const uint8_t QT[64] = {
    2, 16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34, 34, 38, 22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58, 26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83};
static const uint8_t ZZ[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

/* 17 bits do fluxo -> comprimento (com sinal), corrida, nível; dois níveis: 8 bits altos e, se zero, os 9 seguintes */
typedef struct { uint8_t len, run; int16_t lev; } Code;      /* run 64: fim do bloco; 65: escape; len 0: inválido */
static Code s_hi[512], s_lo[2048];                /* 9 bits de cima; se os 6 primeiros são 0, os 11 seguintes */
static float s_qf[64];

static void put_code(uint32_t code, int len, int run, int lev)   /* code alinhado à esquerda em 17 bits */
{
    Code c = {(uint8_t)len, (uint8_t)run, (int16_t)lev};
    if (len <= 9) for (int i = 0; i < 1 << (9 - len); i++) s_hi[(code >> 8) + (uint32_t)i] = c;
    if (!(code >> 11)) {
        int free_ = 17 - len;
        for (int i = 0; i < 1 << free_; i++) s_lo[(code & 2047) + (uint32_t)i] = c;
    }
}
static void add(uint32_t bits, int len, int run, int lev)
{
    put_code(bits << (17 - len), len + 1, run, lev);
    put_code(bits << (17 - len) | 1u << (16 - len), len + 1, run, -lev);
}
void str_init(void)
{
    const char *p = VLC;
    while (*p) {
        uint32_t b = 0; int n = 0, r = 0, l = 0;
        for (; *p != ' '; p++, n++) b = b << 1 | (uint32_t)(*p - '0');
        for (p++; *p != ' '; p++) r = r * 10 + *p - '0';
        for (p++; *p != ','; p++) l = l * 10 + *p - '0';
        p++;
        add(b, n, r, l);
    }
    for (int i = 0; i < 16; i++) add(31u - (uint32_t)i, 14, 0, 16 + i);
    for (int i = 0; i < 9; i++) add(24u - (uint32_t)i, 15, 0, 32 + i);
    for (int i = 0; i < 7; i++) add(31u - (uint32_t)i, 15, 1, 8 + i);
    for (int i = 0; i < 4; i++) add(19u - (uint32_t)i, 16, 1, 15 + i);
    add(20, 16, 6, 3);
    for (int i = 0; i < 6; i++) add(26u - (uint32_t)i, 16, 11 + i, 2);
    for (int i = 0; i < 5; i++) add(31u - (uint32_t)i, 16, 27 + i, 1);
    put_code(2u << 15, 2, 64, 0);
    put_code(1u << 11, 6, 65, 0);
    static const double a[8] = {1.0, 1.387039845, 1.306562965, 1.175875602, 1.0, 0.785694958, 0.541196100, 0.275899379};
    for (int i = 0; i < 64; i++) s_qf[i] = (float)(QT[i] * a[i >> 3] * a[i & 7] / (i ? 64.0 : 8.0));  /* o DC não passa pelo q/8 */
}

/* IDCT AAN em ponto flutuante (jidctflt): colunas e linhas; os fatores já entraram na dequantização */
static inline __attribute__((always_inline)) void idct1(const float *s, int st, float *d, int dt)
{
    float t0 = s[0], t1 = s[2 * st], t2 = s[4 * st], t3 = s[6 * st];
    float t10 = t0 + t2, t11 = t0 - t2, t13 = t1 + t3, t12 = (t1 - t3) * 1.414213562f - t13;
    t0 = t10 + t13; t3 = t10 - t13; t1 = t11 + t12; t2 = t11 - t12;
    float t4 = s[st], t5 = s[3 * st], t6 = s[5 * st], t7 = s[7 * st];
    float z13 = t6 + t5, z10 = t6 - t5, z11 = t4 + t7, z12 = t4 - t7;
    t7 = z11 + z13;
    float u11 = (z11 - z13) * 1.414213562f, z5 = (z10 + z12) * 1.847759065f;
    float u10 = 1.082392200f * z12 - z5, u12 = -2.613125930f * z10 + z5;
    t6 = u12 - t7; t5 = u11 - t6; t4 = u10 + t5;
    d[0] = t0 + t7; d[7 * dt] = t0 - t7; d[dt] = t1 + t6; d[6 * dt] = t1 - t6;
    d[2 * dt] = t2 + t5; d[5 * dt] = t2 - t5; d[4 * dt] = t3 + t4; d[3 * dt] = t3 - t4;
}
static inline uint8_t clamp(int32_t v) { return (uint32_t)v > 255u ? (v < 0 ? 0 : 255) : (uint8_t)v; }

int str_frame(const uint8_t *data, uint32_t size, uint8_t *mb, int w, int h)
{
    const uint16_t *in = (const uint16_t *)data, *end = in + size / 2;
    if (in[1] != 0x3800 || in[3] != 2) return 0;
    float q = (float)in[2];
    int mw = w >> 4, mh = h >> 4;
    in += 4;
    uint32_t acc = (uint32_t)in[0] << 16 | in[1];  /* bits à esquerda; have: válidos */
    int have = 32;
    in += 2;
#define NEED() do { if (have <= 16) { acc |= (uint32_t)(in < end ? *in : 0) << (16 - have); in++; have += 16; } } while (0)
#define DROP(n) do { acc <<= (n); have -= (n); } while (0)
    static const uint8_t off[6] = {1, 0, 2, 3, 4, 5};        /* o fluxo traz Cr, Cb, Y0..Y3 */
    for (int x = 0; x < mw; x++)
        for (int y = 0; y < mh; y++) {
            uint8_t *o = mb + (y * mw + x) * 384;
            for (int b = 0; b < 6; b++) {
                static float c[64] __attribute__((aligned(32))), t[64] __attribute__((aligned(32)));
                uint8_t *p = o + off[b] * 64;
                NEED();
                float dc = (float)((int32_t)acc >> 22) * s_qf[0] + 128.5f;
                DROP(10);
                int k = 0; uint32_t cols = 0;
                for (;;) {
                    NEED();
                    Code e = s_hi[acc >> 23];
                    if (!(acc >> 26)) e = s_lo[(acc >> 15) & 2047];
                    if (!e.len) return 0;
                    if (e.run == 64) { DROP(2); break; }
                    int lev = e.lev, run = e.run;
                    if (run == 65) {
                        run = (int)((acc >> 20) & 63);
                        DROP(12); NEED();
                        lev = (int32_t)acc >> 22;
                        DROP(10);
                    } else DROP(e.len);
                    k += run + 1;
                    if (k > 63) return 0;
                    if (!cols) memset(c, 0, sizeof c);
                    int z = ZZ[k];
                    c[z] = (float)lev * q * s_qf[z];
                    cols |= 1u << (z & 7) | 0x100;
                }
                if (!cols) { memset(p, clamp((int32_t)dc), 64); continue; }
                c[0] = dc; cols |= 1;
                /* colunas com coeficiente; as outras ficam zeradas */
                for (int i = 0; i < 8; i++)
                    if (cols >> i & 1) idct1(c + i, 8, t + i, 8);
                    else for (int j = 0; j < 64; j += 8) t[i + j] = 0;
                for (int i = 0; i < 8; i++) {
                    float r[8];
                    idct1(t + i * 8, 1, r, 1);
                    for (int j = 0; j < 8; j++) p[i * 8 + j] = clamp((int32_t)r[j]);
                }
            }
        }
    return 1;
}
