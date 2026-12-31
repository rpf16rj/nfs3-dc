/* Geometria precisa, a ideia do PGXP do DuckStation: a GTE entrega a posição da tela arredondada para o pixel e sem a profundidade.
 * Aqui cada vértice projetado fica guardado com a fração e a profundidade; o renderer o reencontra pela posição arredondada. */
#pragma once
#include <stdint.h>
typedef struct { uint32_t key; float x, y, w; } PgEnt;     /* key: x, y (11 bits cada) e a geração (10 bits) */
#define PG_SETS 4096
extern PgEnt g_pg[PG_SETS][2];
extern uint32_t g_pg_gen;                                  /* já deslocada: soma 1 << 22 a cada lista desenhada */
extern int g_pgfix;                                        /* menu inicial: 0 = geometria crua do PS1 */
/* O NFS3 projeta os vértices do cenário em 1/4 da escala e refaz os próximos em escala cheia, já girados (matriz identidade):
 * no mesmo polígono vêm vértices das duas contas, com profundidades 4 vezes diferentes. r3, r4: linha z da matriz */
static inline float pg_scale(uint32_t r3, uint32_t r4) { return r3 == 0 && (uint16_t)r4 == 4096 ? 0.25f : 1.0f; }
static inline uint32_t pg_pos(uint32_t xy) { return (xy & 0x7FF) | (xy >> 5 & 0x3FF800); }
static inline uint32_t pg_hash(uint32_t pos) { return (pos ^ pos >> 9) & (PG_SETS - 1); }
/* xy: o que o jogo recebeu; x, y: o mesmo com a fração; w: profundidade */
static inline void pg_put(uint32_t xy, float x, float y, float w)
{
    uint32_t p = pg_pos(xy), k = p | g_pg_gen;
    PgEnt *e = g_pg[pg_hash(p)];
    if (e->key == k) { if (e->w == w) return; if (e->w > w * 1.02f || e->w * 1.02f < w) e[1] = e[0]; }
    else e[1] = e[0];
    e->key = k; e->x = x; e->y = y; e->w = w;
}
/* vértices de um polígono (palavras xy): devolve quantos achou (p[i] = 0 nos outros) */
int pg_poly(const uint32_t *xy, int n, const PgEnt **p);
/* NCLIP quase nulo: refaz a conta com as frações, para não descartar polígono fino que aparece */
int32_t pg_nclip(uint32_t a, uint32_t b, uint32_t c, int32_t v);
static inline void pg_list_done(void) { g_pg_gen += 1u << 22; }
