#include "pgxp.h"
PgEnt g_pg[PG_SETS][2] __attribute__((aligned(32)));
uint32_t g_pg_gen = 2u << 22;
int g_pgfix = 1;

int pg_poly(const uint32_t *xy, int n, const PgEnt **p)
{
    const PgEnt *b[4];
    int hit = 0, amb = 0;
    uint32_t g1 = g_pg_gen - (1u << 22);
    for (int i = 0; i < n; i++) {
        uint32_t k = pg_pos(xy[i]);
        const PgEnt *e = g_pg[pg_hash(k)], *a = 0;
        k += g1;                                  /* vale a geração atual ou a anterior */
        int h1 = !((e[1].key - k) & ~(1u << 22));
        b[i] = 0;
        if (!((e[0].key - k) & ~(1u << 22))) { a = e; if (h1) { b[i] = e + 1; amb++; } } else if (h1) a = e + 1;
        p[i] = a; hit += a != 0;
    }
    if (amb) {                                    /* dois vértices no mesmo pixel: o de profundidade parecida com os vizinhos */
        float r = 0;
        for (int i = 0; i < n; i++) if (p[i] && !b[i]) { r = p[i]->w; break; }
        if (r == 0) for (int i = 0; i < n; i++) if (p[i]) { r = p[i]->w; break; }
        for (int i = 0; i < n; i++) if (b[i]) {
            float d0 = p[i]->w - r, d1 = b[i]->w - r;
            if (d0 < 0) d0 = -d0;
            if (d1 < 0) d1 = -d1;
            if (d1 < d0) p[i] = b[i];
        }
    }
    return hit;
}
int32_t pg_nclip(uint32_t a, uint32_t b, uint32_t c, int32_t v)
{
    uint32_t k[3] = {a, b, c};
    const PgEnt *p[3];
    if (pg_poly(k, 3, p) != 3) return v;
    float s = p[0]->x * (p[1]->y - p[2]->y) + p[1]->x * (p[2]->y - p[0]->y) + p[2]->x * (p[0]->y - p[1]->y);
    return s > 0.02f ? (s < 1 ? 1 : (int32_t)s) : s < -0.02f ? (s > -1 ? -1 : (int32_t)s) : 0;
}
