/* GTE (COP2) emulation following nocash psx-spx "Geometry Transformation Engine".
 *
 * Simplification: MAC1-3 overflow flags are checked on the final 44-bit sum only (not after every partial
 * addition). Everything else (saturation, flags, UNR division, register quirks) follows the documentation. */
#include <string.h>
#include "rt.h"
uint32_t g_gte_nproj;   /* projections (ge.c triple buffering / 3D picture test), main CPU data */
#include "prof.h"

#define D (c->gte_data)
#define C (c->gte_ctrl)

/* data register names */
enum { VXY0, VZ0, VXY1, VZ1, VXY2, VZ2, RGBC, OTZ, IR0, IR1, IR2, IR3, SXY0, SXY1, SXY2, SXYP,
       SZ0, SZ1, SZ2, SZ3, RGB0, RGB1, RGB2, RES1, MAC0, MAC1, MAC2, MAC3, IRGB, ORGB, LZCS, LZCR };
/* control register names */
enum { RT0, RT1, RT2, RT3, RT4, TRX, TRY, TRZ, L0, L1, L2, L3, L4, RBK, GBK, BBK,
       LR0, LR1, LR2, LR3, LR4, RFC, GFC, BFC, OFX, OFY, H, DQA, DQB, ZSF3, ZSF4, FLAG };

static uint32_t g_flag;
uint32_t g_gte_rtpt, g_gte_err[32], g_gte_count[64];   /* debug: RTPT count and error-flag histogram */
uint8_t g_gte_unr[0x101];   /* UNR division table, also used by the inline fast paths (gte_fast.h) */
#define g_unr g_gte_unr

static void unr_init(void)
{
    for (int i = 0; i <= 0x100; i++) {
        int v = (0x40000 / (i + 0x100) + 1) / 2 - 0x101;
        g_unr[i] = (uint8_t)(v < 0 ? 0 : v);
    }
}

void gte_init(void) { unr_init(); }   /* the inline fast paths need the table before the first command */

static inline int16_t lo16(uint32_t v) { return (int16_t)(v & 0xFFFF); }
static inline int16_t hi16(uint32_t v) { return (int16_t)(v >> 16); }

/* matrix element access: m = base control register (RT0, L0, LR0) */
static inline int32_t mat(PsxCpu *c, int m, int row, int col)
{
    int idx = row * 3 + col;
    uint32_t w = C[m + idx / 2];
    return (idx & 1) ? hi16(w) : lo16(w);
}

static inline int32_t vx(PsxCpu *c, int n) { return lo16(D[VXY0 + n * 2]); }
static inline int32_t vy(PsxCpu *c, int n) { return hi16(D[VXY0 + n * 2]); }
static inline int32_t vz(PsxCpu *c, int n) { return lo16(D[VZ0 + n * 2]); }

/* Performance: the PSP CPU is 32-bit. A 64-bit product of two 64-bit operands becomes a library call (__muldi3),
 * a 64-bit division even more so. All products here are 32x32->64 (one MIPS mult) via M(), shifts are constant. */
#define M(a, b) ((int64_t)(int32_t)(a) * (int32_t)(b))

/* ---- MAC / IR / colour helpers ---------------------------------------------------------------------- */

static inline int64_t mac_check(int i, int64_t v)
{
    if (v > 0x7FFFFFFFFFFLL) g_flag |= 1u << (31 - i);        /* bits 30,29,28 for MAC1..3 */
    else if (v < -0x80000000000LL) g_flag |= 1u << (28 - i);  /* bits 27,26,25 */
    return v;
}

static inline void set_mac(PsxCpu *c, int i, int64_t v, int shift)
{
    mac_check(i, v);
    D[MAC0 + i] = (uint32_t)(int32_t)(shift ? (v >> 12) : v);
}

static inline void set_mac0(PsxCpu *c, int64_t v)
{
    if (v > 0x7FFFFFFFLL) g_flag |= 1u << 16;
    else if (v < -0x80000000LL) g_flag |= 1u << 15;
    D[MAC0] = (uint32_t)(int32_t)v;
}

static inline void set_ir(PsxCpu *c, int i, int32_t v, int lm)
{
    int32_t lo = lm ? 0 : -0x8000;
    if (v < lo) { v = lo; g_flag |= 1u << (25 - i); }
    else if (v > 0x7FFF) { v = 0x7FFF; g_flag |= 1u << (25 - i); }
    D[IR0 + i] = (uint32_t)v;
}

static inline void set_ir0(PsxCpu *c, int64_t v)
{
    if (v < 0) { v = 0; g_flag |= 1u << 12; }
    else if (v > 0x1000) { v = 0x1000; g_flag |= 1u << 12; }
    D[IR0] = (uint32_t)v;
}

static inline void macs_to_irs(PsxCpu *c, int lm)
{
    set_ir(c, 1, (int32_t)D[MAC1], lm);
    set_ir(c, 2, (int32_t)D[MAC2], lm);
    set_ir(c, 3, (int32_t)D[MAC3], lm);
}

static inline uint32_t col_sat(int i, int32_t v)
{
    if (v < 0) { v = 0; g_flag |= 1u << (22 - i); }
    else if (v > 255) { v = 255; g_flag |= 1u << (22 - i); }
    return (uint32_t)v;
}

/* push MAC1-3 >> 4 as a colour into the RGB FIFO (code byte from RGBC) */
static inline void push_color(PsxCpu *c)
{
    uint32_t r = col_sat(1, (int32_t)D[MAC1] >> 4);
    uint32_t g = col_sat(2, (int32_t)D[MAC2] >> 4);
    uint32_t b = col_sat(3, (int32_t)D[MAC3] >> 4);
    D[RGB0] = D[RGB1];
    D[RGB1] = D[RGB2];
    D[RGB2] = r | (g << 8) | (b << 16) | (D[RGBC] & 0xFF000000u);
}

static inline void push_sz(PsxCpu *c, int64_t v)
{
    if (v < 0) { v = 0; g_flag |= 1u << 18; }
    else if (v > 0xFFFF) { v = 0xFFFF; g_flag |= 1u << 18; }
    D[SZ0] = D[SZ1]; D[SZ1] = D[SZ2]; D[SZ2] = D[SZ3];
    D[SZ3] = (uint32_t)v;
}

static inline void push_sxy(PsxCpu *c, int64_t x, int64_t y)
{
    if (x < -0x400) { x = -0x400; g_flag |= 1u << 14; } else if (x > 0x3FF) { x = 0x3FF; g_flag |= 1u << 14; }
    if (y < -0x400) { y = -0x400; g_flag |= 1u << 13; } else if (y > 0x3FF) { y = 0x3FF; g_flag |= 1u << 13; }
    D[SXY0] = D[SXY1]; D[SXY1] = D[SXY2];
    D[SXY2] = ((uint32_t)x & 0xFFFF) | ((uint32_t)y << 16);
}

static inline int clz16(uint32_t v) { return __builtin_clz(v) - 16; }   /* v != 0 */

/* H / SZ3 with the hardware's unsigned Newton-Raphson division */
static uint32_t divide(uint32_t h, uint32_t sz3)
{
    if (h < sz3 * 2) {
        int z = clz16(sz3);
        uint32_t n = h << z;
        uint32_t d = sz3 << z;
        uint32_t u = g_unr[(d - 0x7FC0) >> 7] + 0x101;
        d = (0x2000080 - d * u) >> 8;
        d = (0x0000080 + d * u) >> 8;
        uint64_t q = ((uint64_t)n * d + 0x8000) >> 16;
        return q > 0x1FFFF ? 0x1FFFF : (uint32_t)q;
    }
    g_flag |= 1u << 17;
    return 0x1FFFF;
}

/* ---- commands ------------------------------------------------------------------------------------------ */

static void rtp(PsxCpu *c, int n, int sf, int lm, int last)
{
    int shift = sf ? 12 : 0;
    int32_t x = vx(c, n), y = vy(c, n), z = vz(c, n);
    /* 16x16-bit products fit in 32 bits; only the sums with TR<<12 need 64 */
    int64_t m1 = ((int64_t)(int32_t)C[TRX] << 12) + M(mat(c, RT0, 0, 0), x) + M(mat(c, RT0, 0, 1), y) + M(mat(c, RT0, 0, 2), z);
    int64_t m2 = ((int64_t)(int32_t)C[TRY] << 12) + M(mat(c, RT0, 1, 0), x) + M(mat(c, RT0, 1, 1), y) + M(mat(c, RT0, 1, 2), z);
    int64_t m3 = ((int64_t)(int32_t)C[TRZ] << 12) + M(mat(c, RT0, 2, 0), x) + M(mat(c, RT0, 2, 1), y) + M(mat(c, RT0, 2, 2), z);
    set_mac(c, 1, m1, shift);
    set_mac(c, 2, m2, shift);
    set_mac(c, 3, m3, shift);
    set_ir(c, 1, (int32_t)D[MAC1], lm);
    set_ir(c, 2, (int32_t)D[MAC2], lm);
    /* IR3 quirk: saturation flag from MAC3 >> 12 when sf = 0 */
    {
        int32_t v = (int32_t)D[MAC3];
        int32_t lo = lm ? 0 : -0x8000;
        int32_t sat = v < lo ? lo : v > 0x7FFF ? 0x7FFF : v;
        int32_t chk = (int32_t)(m3 >> 12);
        if (chk < -0x8000 || chk > 0x7FFF) g_flag |= 1u << 22;
        D[IR3] = (uint32_t)sat;
    }
    push_sz(c, m3 >> 12);
    uint32_t q = divide(C[H] & 0xFFFF, D[SZ3]);
    /* 16:9 (settings.txt widescreen=1): projected x squeezed to 3/4 around the screen centre (OFX), the picture is
     * stretched to the full 480-pixel screen at presentation - the GTE widescreen method (as DuckStation's hack): no
     * game patch, but the game still culls with its 4:3 view, so objects can appear late at the side edges */
    int64_t px = M(q, g_widescreen ? (int16_t)D[IR1] * 3 / 4 : (int16_t)D[IR1]);
    int64_t sx = px + (int32_t)C[OFX];
    int64_t sy = M(q, (int16_t)D[IR2]) + (int32_t)C[OFY];
    set_mac0(c, sx); set_mac0(c, sy);
    push_sxy(c, sx >> 16, sy >> 16);
    g_gte_nproj++;                     /* projections per picture (ge.c triple buffering) */
    if (g_pgxp && g_widescreen && g_hires)
        ge_mark_3d_precise(D[SXY2], (float)(int32_t)sx * (1.0f / 65536.0f), (float)(int32_t)sy * (1.0f / 65536.0f),
                           (float)(int32_t)D[SZ3]);
    if (last) {
        int64_t p = M(q, (int16_t)C[DQA]) + (int32_t)C[DQB];
        set_mac0(c, p);
        set_ir0(c, p >> 12);
    }
}

/* MAC = BK*0x1000 + LR*IR (light colour); used by NC* commands */
static void mul_mat_vec(PsxCpu *c, int m, int32_t v1, int32_t v2, int32_t v3, int32_t t1, int32_t t2, int32_t t3,
                        int sf, int lm)
{
#ifdef __sh__
    if (sf) {
        int16_t v[4] __attribute__((aligned(4))) = {(int16_t)v1, (int16_t)v2, (int16_t)v3, 0};
        int32_t a, b, d; int o;
        gtef_mat3(&C[m], v, &a, &b, &d);
        a = gtef_mac1(1, t1, a, &g_flag, &o); b = gtef_mac1(2, t2, b, &g_flag, &o); d = gtef_mac1(3, t3, d, &g_flag, &o);
        D[MAC1] = (uint32_t)a; D[MAC2] = (uint32_t)b; D[MAC3] = (uint32_t)d;
        D[IR1] = (uint32_t)gtef_ir(1, a, lm, &g_flag); D[IR2] = (uint32_t)gtef_ir(2, b, lm, &g_flag); D[IR3] = (uint32_t)gtef_ir(3, d, lm, &g_flag);
        return;
    }
#endif
    int shift = sf ? 12 : 0;
    set_mac(c, 1, ((int64_t)t1 << 12) + M(mat(c, m, 0, 0), v1) + M(mat(c, m, 0, 1), v2) + M(mat(c, m, 0, 2), v3), shift);
    set_mac(c, 2, ((int64_t)t2 << 12) + M(mat(c, m, 1, 0), v1) + M(mat(c, m, 1, 1), v2) + M(mat(c, m, 1, 2), v3), shift);
    set_mac(c, 3, ((int64_t)t3 << 12) + M(mat(c, m, 2, 0), v1) + M(mat(c, m, 2, 1), v2) + M(mat(c, m, 2, 2), v3), shift);
    macs_to_irs(c, lm);
}

static inline int32_t ir(PsxCpu *c, int i) { return (int16_t)D[IR0 + i]; }

/* depth cue: MAC = MAC + (FC - MAC) * IR0, starting from MAC1-3 in "<<12" units */
static void depth_cue_from(PsxCpu *c, int64_t m1, int64_t m2, int64_t m3, int sf, int lm)
{
    int shift = sf ? 12 : 0;
    int32_t i0 = ir(c, 0);
    if (sf) {                                     /* 32 bits: |FC| < 2^20 e |m| < 2^28 (sempre nos comandos de cor) */
        int64_t m[3] = {m1, m2, m3};
        int ok = 1;
        for (int i = 0; i < 3; i++) ok &= (uint32_t)((int32_t)C[RFC + i] + 0x100000) < 0x200000u;
        if (ok) {
            for (int i = 0; i < 3; i++) {
                int32_t b = (int32_t)m[i], d = (int32_t)C[RFC + i] + ((-b) >> 12);
                int32_t q = gtef_clamp(d, -0x8000, 0x7FFF), v = (q * i0 + b) >> 12, w = gtef_clamp(v, lm ? 0 : -0x8000, 0x7FFF);
                if (q != d || w != v) g_flag |= 1u << (24 - i);
                D[MAC1 + i] = (uint32_t)v; D[IR1 + i] = (uint32_t)w;
            }
            return;
        }
    }
    /* (FC<<12 - MAC) saturated through IR with lm=0, then MAC += IR*IR0 */
    set_mac(c, 1, ((int64_t)(int32_t)C[RFC] << 12) - m1, shift);
    set_mac(c, 2, ((int64_t)(int32_t)C[GFC] << 12) - m2, shift);
    set_mac(c, 3, ((int64_t)(int32_t)C[BFC] << 12) - m3, shift);
    macs_to_irs(c, 0);
    set_mac(c, 1, M(ir(c, 1), i0) + m1, shift);
    set_mac(c, 2, M(ir(c, 2), i0) + m2, shift);
    set_mac(c, 3, M(ir(c, 3), i0) + m3, shift);
    macs_to_irs(c, lm);
}

static void ncx(PsxCpu *c, int n, int sf, int lm, int mode)   /* mode 0 NCS, 1 NCCS, 2 NCDS */
{
    mul_mat_vec(c, L0, vx(c, n), vy(c, n), vz(c, n), 0, 0, 0, sf, lm);
    mul_mat_vec(c, LR0, ir(c, 1), ir(c, 2), ir(c, 3), (int32_t)C[RBK], (int32_t)C[GBK], (int32_t)C[BBK], sf, lm);
    if (mode) {
        int32_t r = D[RGBC] & 0xFF, g = (D[RGBC] >> 8) & 0xFF, b = (D[RGBC] >> 16) & 0xFF;
        int32_t m1 = (r * ir(c, 1)) << 4, m2 = (g * ir(c, 2)) << 4, m3 = (b * ir(c, 3)) << 4;
        if (mode == 2) depth_cue_from(c, m1, m2, m3, sf, lm);
        else {
            int shift = sf ? 12 : 0;
            set_mac(c, 1, m1, shift); set_mac(c, 2, m2, shift); set_mac(c, 3, m3, shift);
            macs_to_irs(c, lm);
        }
    }
    push_color(c);
}

static void gte_cmd_impl(PsxCpu *c, uint32_t insn);

#ifdef __sh__
/* RTPS/RTPT (sf = 1, lm = 0) na FPU: a matriz de rotação + translação fica no XMTRX, um ftrv por vértice e um fdiv para
 * H/Z. Os resultados podem diferir em 1 unidade do GTE; o mesmo vértice sempre dá o mesmo ponto, então não abre fresta.
 * Os bits de FLAG saem dos mesmos limites. */
#include <dc/matrix.h>
static float s_wk;                               /* escala da matriz atual: pg_scale */
static void __attribute__((noinline)) mat_put(PsxCpu *c)
{
    static float m[16] __attribute__((aligned(32)));
    const int16_t *r = (const int16_t *)&C[RT0];
    const float k = 1.0f / 4096.0f;
    for (int i = 0; i < 3; i++) {
        m[i] = (float)r[i * 3] * k; m[4 + i] = (float)r[i * 3 + 1] * k; m[8 + i] = (float)r[i * 3 + 2] * k;
        m[12 + i] = (float)(int32_t)C[TRX + i];
    }
    m[3] = m[7] = m[11] = 0; m[15] = 1;
    mat_load((const matrix_t *)m);
    c->mat_ok = 1;
    s_wk = pg_scale(C[RT0 + 3], C[RT0 + 4]);
}
static inline __attribute__((always_inline)) uint32_t rtp_f(PsxCpu *c, int n, float h, float ofx, float ofy, int last)
{
    const int16_t *v = (const int16_t *)&D[n * 2];
    register float x __asm__("fr4") = (float)v[0];
    register float y __asm__("fr5") = (float)v[1];
    register float z __asm__("fr6") = (float)v[2];
    register float w __asm__("fr7") = 1.0f;
    __asm__("ftrv xmtrx,fv4" : "+f"(x), "+f"(y), "+f"(z), "+f"(w));
    uint32_t flag = 0;
    int32_t m1 = (int32_t)x, m2 = (int32_t)y, m3 = (int32_t)z;
    float X = x, Y = y, Z = z, q;
    D[MAC1] = (uint32_t)m1; D[MAC2] = (uint32_t)m2; D[MAC3] = (uint32_t)m3;
    if (__builtin_expect((uint32_t)(m1 + 0x8000) > 0xFFFFu, 0)) { flag |= 1u << 24; m1 = m1 < 0 ? -0x8000 : 0x7FFF; X = (float)m1; }
    if (__builtin_expect((uint32_t)(m2 + 0x8000) > 0xFFFFu, 0)) { flag |= 1u << 23; m2 = m2 < 0 ? -0x8000 : 0x7FFF; Y = (float)m2; }
    uint32_t sz = (uint32_t)m3;
    if (__builtin_expect(sz > 0x7FFFu, 0)) {
        if (m3 > 0x7FFF || m3 < -0x8000) flag |= 1u << 22;
        if (m3 < 0) { sz = 0; flag |= 1u << 18; } else if (m3 > 0xFFFF) { sz = 0xFFFF; Z = 65535.0f; flag |= 1u << 18; }
        m3 = m3 > 0x7FFF ? 0x7FFF : m3 < -0x8000 ? -0x8000 : m3;
    }
    D[IR1] = (uint32_t)m1; D[IR2] = (uint32_t)m2; D[IR3] = (uint32_t)m3;
    uint32_t s1 = D[SZ1], s2 = D[SZ2], s3 = D[SZ3];
    D[SZ0] = s1; D[SZ1] = s2; D[SZ2] = s3; D[SZ3] = sz;
    if (__builtin_expect(h < Z + Z, 1)) q = h / Z; else { q = 131071.0f / 65536.0f; flag |= 1u << 17; }
    float px = X * q + ofx, py = Y * q + ofy;
    int32_t sx = (int32_t)px, sy = (int32_t)py;   /* ofx/ofy já com +4096: trunc = floor */
    sx -= 4096; sy -= 4096;
    if (__builtin_expect((uint32_t)(sx + 0x400) > 0x7FFu, 0)) { flag |= 1u << 14; if (sx > 32767) flag |= 1u << 16; if (sx < -32768) flag |= 1u << 15; sx = sx < 0 ? -0x400 : 0x3FF; }
    if (__builtin_expect((uint32_t)(sy + 0x400) > 0x7FFu, 0)) { flag |= 1u << 13; if (sy > 32767) flag |= 1u << 16; if (sy < -32768) flag |= 1u << 15; sy = sy < 0 ? -0x400 : 0x3FF; }
    uint32_t p1 = D[SXY1], p2 = D[SXY2];
    D[SXY0] = p1; D[SXY1] = p2; D[SXY2] = ((uint32_t)sx & 0xFFFF) | (uint32_t)sy << 16;
    if (__builtin_expect(g_pgfix, 1) && !(flag & 3u << 23)) pg_put(D[SXY2], px - 4096.0f, py - 4096.0f, (Z < h * 0.5f ? h * 0.5f : Z) * s_wk);
    if (last) {
        float p = q * 65536.0f * (float)(int16_t)C[DQA] + (float)(int32_t)C[DQB];
        int32_t i = (int32_t)(p * (1.0f / 4096.0f));
        D[MAC0] = (uint32_t)(int32_t)p;
        if ((uint32_t)i > 0x1000u) { if (p < 0 || i > 0x1000) flag |= 1u << 12; i = i < 0 ? 0 : 0x1000; }
        D[IR0] = (uint32_t)i;
    }
    return flag;
}
static inline __attribute__((always_inline)) void rtp_fpu(PsxCpu *c, int three, int fl)
{
    if (!c->mat_ok) mat_put(c);
    const float k = 1.0f / 65536.0f;
    float h = (float)(int32_t)(C[H] & 0xFFFF), ox = (float)(int32_t)C[OFX] * k + 4096.0f, oy = (float)(int32_t)C[OFY] * k + 4096.0f;
    uint32_t f;
    if (three) { f = rtp_f(c, 0, h, ox, oy, 0); f |= rtp_f(c, 1, h, ox, oy, 0); f |= rtp_f(c, 2, h, ox, oy, 1); }
    else f = rtp_f(c, 0, h, ox, oy, 1);
    if (fl) C[FLAG] = f & GTE_FLAG_ERR ? f | 0x80000000u : f;
}
#endif

/* RT_EXTRA=-DNFS3_GTE_PHASE: the outlined commands count as "GTE" in the sampling profiler (prof.c) */
#ifdef NFS3_GTE_PHASE
#define GTE_PH(x) do { PHASE_BEGIN(PH_GTE); g_gte_count[insn & 63]++; x; PHASE_END(); } while (0)
#else
#define GTE_PH(x) x
#endif
void gte_rtps_o(PsxCpu *c, uint32_t insn) { GTE_PH(gte_rtp_fast(c, insn, 0, 1)); }
void gte_rtpt_o(PsxCpu *c, uint32_t insn) { GTE_PH(gte_rtp_fast(c, insn, 1, 1)); }
void gte_mvmva_o(PsxCpu *c, uint32_t insn) { GTE_PH(gte_mvmva_fast(c, insn, 1)); }
void gte_rtps_nf(PsxCpu *c, uint32_t insn) { GTE_PH(gte_rtp_fast(c, insn, 0, 0)); }
void gte_rtpt_nf(PsxCpu *c, uint32_t insn) { GTE_PH(gte_rtp_fast(c, insn, 1, 0)); }
void gte_mvmva_nf(PsxCpu *c, uint32_t insn) { GTE_PH(gte_mvmva_fast(c, insn, 0)); }
void gte_dpcs_o(PsxCpu *c, uint32_t insn) { GTE_PH(gte_dpcs_fast(c, insn, 1)); }
#ifdef __sh__
/* DPCT: névoa nas três cores da fila. FC - cor*16 e o produto por IR0 cabem em 32 bits */
void gte_dpct_o(PsxCpu *c, uint32_t insn)
{
    int32_t f[3] = {(int32_t)C[RFC], (int32_t)C[GFC], (int32_t)C[BFC]}, i0 = (int16_t)D[IR0], m2 = 0, w = 0;
    if (((insn >> 19) & 1) == 0 || (uint32_t)f[0] > 0x7FFF || (uint32_t)f[1] > 0x7FFF || (uint32_t)f[2] > 0x7FFF || i0 < 0 || i0 > 0x1000) {
        gte_cmd_slow(c, insn); return;
    }
    uint32_t code = D[RGBC] & 0xFF000000u;        /* com IR0 em 0..1 nada satura além da cor */
    uint32_t in[3] = {D[RGB0], D[RGB1], D[RGB2]};
    for (int k = 0; k < 3; k++) {
        uint32_t rgb = code;
        for (int i = 0; i < 3; i++) {
            int32_t m = (int32_t)((in[k] >> (8 * i)) & 0xFF) << 4;
            m2 = m + ((f[i] - m) * i0 >> 12); w = m2 >> 4;
            rgb |= (uint32_t)(w > 255 ? 255 : w) << (8 * i);
            if (k == 2) { D[MAC1 + i] = (uint32_t)m2; D[IR1 + i] = (uint32_t)m2; }
        }
        D[RGB0 + k] = rgb;
    }
    C[FLAG] = 0;
}
#endif
#define GTE_DEF_V(k)     void gte_mv_##k(PsxCpu *c) { const uint32_t insn = 0x##k##u; GTE_PH(gte_mvmva_fast(c, insn, 1)); }     void gte_mv_##k##_nf(PsxCpu *c) { const uint32_t insn = 0x##k##u; GTE_PH(gte_mvmva_fast(c, insn, 0)); }
GTE_MVMVA_VARIANTS(GTE_DEF_V)
#ifdef __sh__
void gte_rtps_k(PsxCpu *c) { rtp_fpu(c, 0, 1); }
#else
void gte_rtps_k(PsxCpu *c) { const uint32_t insn = 0x4a180001u; GTE_PH(gte_rtp_fast(c, insn, 0, 1)); }
#endif
#ifdef __sh__
void gte_rtps_k_nf(PsxCpu *c) { rtp_fpu(c, 0, 0); }
#else
void gte_rtps_k_nf(PsxCpu *c) { const uint32_t insn = 0x4a180001u; GTE_PH(gte_rtp_fast(c, insn, 0, 0)); }
#endif
#ifdef __sh__
void gte_rtpt_k(PsxCpu *c) { rtp_fpu(c, 1, 1); }
#else
void gte_rtpt_k(PsxCpu *c) { const uint32_t insn = 0x4a280030u; GTE_PH(gte_rtp_fast(c, insn, 1, 1)); }
#endif
#ifdef __sh__
void gte_rtpt_k_nf(PsxCpu *c) { rtp_fpu(c, 1, 0); }
#else
void gte_rtpt_k_nf(PsxCpu *c) { const uint32_t insn = 0x4a280030u; GTE_PH(gte_rtp_fast(c, insn, 1, 0)); }
#endif

void gte_flag_poison_hit(uint32_t unused)
{
    static int n;
    (void)unused;
    if (n++ < 50)
        logf_("GTE FLAG read after a FLAG-free command (recomp flagflow assumption broken) in %08x\n",
              (unsigned)g_trace[(g_trace_pos - 1) & (TRACE_SIZE - 1)]);
}

/* settings.txt membench=2: self-test of the sf = 1 fast cores against the reference paths (random registers, incl.
 * extreme values), then timing of the fast paths (ns per command, with and without FLAG) */
static uint32_t g_rng = 12345;
static uint32_t rnd(void) { g_rng = g_rng * 1664525u + 1013904223u; return g_rng ^ (g_rng >> 15); }
static uint32_t rnd_val(void)
{
    uint32_t r = rnd();
    switch (rnd() & 7) {
    case 0: return r;                                   /* anything */
    case 1: return 0x7FFF7FFFu ^ (r & 0x00030003u);     /* near the 16-bit maximum */
    case 2: return 0x80008000u | (r & 0x00030003u);     /* near the 16-bit minimum */
    default: return r & 0x0FFF0FFFu;                    /* typical */
    }
}
static void gte_selftest(void)
{
    static PsxCpu a, b;
    static const uint32_t insns[] = {0x4a180001u, 0x4a280030u, 0x4a180401u, 0x4a280430u, 0x4a498012u, 0x4a4a6012u,
                                     0x4a486012u, 0x4a4c6012u, 0x4a40e012u, 0x4a4be012u, 0x4a49e412u, 0x4a41a012u,
                                     0x4a780010u, 0x4a780410u, 0x4a700010u, 0x4a700410u};
    int bad = 0;
    for (int it = 0; it < 200000 && bad < 8; it++) {
        for (int i = 0; i < 32; i++) { a.gte_data[i] = rnd_val(); a.gte_ctrl[i] = rnd_val(); }
        if (rnd() & 1) for (int i = 5; i < 8; i++) a.gte_ctrl[i] = rnd();          /* translations: full 32 bit */
        if (rnd() & 1) { a.gte_ctrl[24] = rnd(); a.gte_ctrl[25] = rnd(); a.gte_ctrl[28] = rnd(); }
        a.gte_ctrl[26] = rnd() & 0xFFFF;
        b = a;
        uint32_t insn = insns[rnd() % (sizeof insns / sizeof insns[0])];
        if ((insn & 63) == 0x12) { gte_mvmva_fast2(&a, insn, 1, 1); gte_mvmva_fast2(&b, insn, 1, 0); }
        else if ((insn & 63) == 0x10) { gte_dpcs_fast(&a, insn, 1); gte_cmd_impl(&b, insn); }
        else { gte_rtp_fast(&a, insn, (insn & 63) == 0x30, 1); gte_rtp_ref(&b, insn, (insn & 63) == 0x30, 1); }
        if (memcmp(a.gte_data, b.gte_data, sizeof a.gte_data) || a.gte_ctrl[31] != b.gte_ctrl[31]) {
            bad++;
            logf_("gte selftest MISMATCH insn %08x it %d:", (unsigned)insn, it);
            for (int i = 0; i < 32; i++)
                if (a.gte_data[i] != b.gte_data[i]) logf_(" d%d %08x/%08x", i, (unsigned)a.gte_data[i], (unsigned)b.gte_data[i]);
            logf_(" flag %08x/%08x\n", (unsigned)a.gte_ctrl[31], (unsigned)b.gte_ctrl[31]);
        }
    }
    logf_("gte selftest: %d mismatches\n", bad);
}

#ifdef __sh__
static void gte_fpu_test(void)                    /* valores de jogo: maior diferença contra a referência */
{
    static PsxCpu a, b;
    static uint32_t dif[33], n1; int bad = 0;
    for (int it = 0; it < 100000; it++) {
        for (int i = 0; i < 32; i++) { a.gte_data[i] = 0; a.gte_ctrl[i] = 0; }
        for (int i = 0; i < 5; i++) a.gte_ctrl[i] = (rnd() & 0x1FFF1FFF) - 0x10001000;
        for (int i = 0; i < 6; i++) a.gte_data[i] = (rnd() & 0x0FFF0FFF) - 0x08000800;
        a.gte_ctrl[5] = (rnd() & 0x3FFF) - 0x2000; a.gte_ctrl[6] = (rnd() & 0x3FFF) - 0x2000; a.gte_ctrl[7] = rnd() & 0x7FFF;
        a.gte_ctrl[24] = 160 << 16; a.gte_ctrl[25] = 120 << 16; a.gte_ctrl[26] = 200 + (rnd() & 255);
        a.gte_ctrl[27] = (uint32_t)-300; a.gte_ctrl[28] = 0x1000000;
        a.mat_ok = 0; b = a;
        gte_rtpt_k(&a); gte_rtp_ref(&b, 0x4a280030u, 1, 1);
        for (int i = 0; i < 32; i++) {
            int32_t d;
            if (i >= 12 && i <= 14) { int dx = (int16_t)a.gte_data[i] - (int16_t)b.gte_data[i], dy = (int16_t)(a.gte_data[i] >> 16) - (int16_t)(b.gte_data[i] >> 16); if (dx < 0) dx = -dx; if (dy < 0) dy = -dy; d = dx > dy ? dx : dy; if (d == 1) n1++; }
            else d = (int32_t)(a.gte_data[i] - b.gte_data[i]);
            if (d < 0) d = -d;
            if ((uint32_t)d > dif[i]) dif[i] = (uint32_t)d;
        }
        if (a.gte_ctrl[31] != b.gte_ctrl[31] && bad++ < 6) logf_("gte fpu flag %08x ref %08x\n", (unsigned)a.gte_ctrl[31], (unsigned)b.gte_ctrl[31]);
    }
    logf_("gte fpu: flags diferentes %d/100000, pontos com 1 pixel de diferenca %u/300000, maiores:", bad, (unsigned)n1);
    for (int i = 0; i < 32; i++) if (dif[i]) logf_(" d%d %u", i, (unsigned)dif[i]);
    logf_("\n");
}
#endif

static void __attribute__((noinline)) gte_nop_b(PsxCpu *c, uint32_t insn) { c->gte_ctrl[31] = insn; }
static void gte_mvmva_k_b(PsxCpu *c, uint32_t insn) { (void)insn; gte_mv_4a498012_nf(c); }
static void gte_rtps_k_b(PsxCpu *c, uint32_t insn) { (void)insn; gte_rtps_k_nf(c); }
static void __attribute__((noinline)) gte_div_b(PsxCpu *c, uint32_t insn)
{
    uint32_t f = 0;
    c->gte_data[8] = gtef_divide(c->gte_ctrl[26] & 0xFFFF, (c->gte_data[1] & 0x3FF) + 400, &f);
    (void)insn;
}

void gte_bench(void)
{
    gte_selftest();
#ifdef __sh__
    gte_fpu_test();
#endif
    static PsxCpu cc;
    PsxCpu *c = &cc;
    static const uint32_t m[5] = {0x00000F80u, 0x02000100u, 0x0F00FE00u, 0x00400010u, 0x00000FF0u};
    for (int i = 0; i < 5; i++) c->gte_ctrl[i] = m[i];
    c->gte_ctrl[5] = 100; c->gte_ctrl[6] = -50; c->gte_ctrl[7] = 3000;
    c->gte_ctrl[24] = 160 << 16; c->gte_ctrl[25] = 120 << 16; c->gte_ctrl[26] = 300;
    c->gte_ctrl[27] = (uint32_t)-100; c->gte_ctrl[28] = 0x1400000;
    const int N = 200000;
    void (*const fns[10])(PsxCpu *, uint32_t) = {gte_rtps_o, gte_rtps_nf, gte_rtpt_o, gte_rtpt_nf, gte_mvmva_o, gte_mvmva_nf, gte_nop_b, gte_div_b, gte_mvmva_k_b, gte_rtps_k_b};
    static const char *const names[10] = {"rtps", "rtps nf", "rtpt", "rtpt nf", "mvmva", "mvmva nf", "call only", "divide", "mvmva nf const", "rtps nf const"};
    const uint32_t insn[10] = {0x4a180001u, 0x4a180001u, 0x4a280030u, 0x4a280030u, 0x4a498012u, 0x4a498012u, 0, 0, 0, 0};
    for (int k = 0; k < 10; k++) {
        uint64_t t0 = now_us();
        for (int i = 0; i < N; i++) {
            c->gte_data[0] = (uint32_t)((i & 255) | ((i & 511) << 16)); c->gte_data[1] = (uint32_t)(i & 1023);
            c->gte_data[2] = c->gte_data[0] ^ 0x00400040u; c->gte_data[3] = 500;
            c->gte_data[4] = c->gte_data[0] ^ 0x00200010u; c->gte_data[5] = 700;
            fns[k](c, insn[k]);
        }
        uint64_t t1 = now_us();
        logf_("gtebench: %s %u ns\n", names[k], (unsigned)((t1 - t0) * 1000 / N));
    }
}

void gte_cmd_slow(PsxCpu *c, uint32_t insn)
{
    PHASE_BEGIN(PH_GTE);
    g_gte_count[insn & 63]++;
    gte_cmd_impl(c, insn);
    PHASE_END();
}

static void gte_cmd_impl(PsxCpu *c, uint32_t insn)
{
    static int init;
    if (!init) { unr_init(); init = 1; }
    int sf = (insn >> 19) & 1, lm = (insn >> 10) & 1;
    int shift = sf ? 12 : 0;
    g_flag = 0;
    switch (insn & 63) {
    case 0x01: rtp(c, 0, sf, lm, 1); break;                              /* RTPS */
    case 0x30:                                                           /* RTPT */
        rtp(c, 0, sf, lm, 0); rtp(c, 1, sf, lm, 0); rtp(c, 2, sf, lm, 1);
        break;
    case 0x06: {                                                         /* NCLIP */
        int32_t x0 = lo16(D[SXY0]), y0 = hi16(D[SXY0]), x1 = lo16(D[SXY1]), y1 = hi16(D[SXY1]);
        int32_t x2 = lo16(D[SXY2]), y2 = hi16(D[SXY2]);
        set_mac0(c, M(x0, y1) + M(x1, y2) + M(x2, y0) - M(x0, y2) - M(x1, y0) - M(x2, y1));
        break;
    }
    case 0x0C: {                                                         /* OP (outer product) */
        int32_t d1 = lo16(C[RT0]), d2 = lo16(C[RT2]), d3 = lo16(C[RT4]);
        int32_t i1 = ir(c, 1), i2 = ir(c, 2), i3 = ir(c, 3);
        set_mac(c, 1, M(i3, d2) - M(i2, d3), shift);
        set_mac(c, 2, M(i1, d3) - M(i3, d1), shift);
        set_mac(c, 3, M(i2, d1) - M(i1, d2), shift);
        macs_to_irs(c, lm);
        break;
    }
    case 0x10: {                                                         /* DPCS */
        int64_t r = D[RGBC] & 0xFF, g = (D[RGBC] >> 8) & 0xFF, b = (D[RGBC] >> 16) & 0xFF;
        depth_cue_from(c, r << 16, g << 16, b << 16, sf, lm);
        push_color(c);
        break;
    }
    case 0x2A:                                                           /* DPCT */
        for (int i = 0; i < 3; i++) {
            uint32_t col = D[RGB0];
            int64_t r = col & 0xFF, g = (col >> 8) & 0xFF, b = (col >> 16) & 0xFF;
            depth_cue_from(c, r << 16, g << 16, b << 16, sf, lm);
            push_color(c);
        }
        break;
    case 0x11:                                                           /* INTPL */
        depth_cue_from(c, ir(c, 1) << 12, ir(c, 2) << 12, ir(c, 3) << 12, sf, lm);
        push_color(c);
        break;
    case 0x12: {                                                         /* MVMVA */
        int mx = (insn >> 17) & 3, vv = (insn >> 15) & 3, tv = (insn >> 13) & 3;
        int32_t v1, v2, v3, t1 = 0, t2 = 0, t3 = 0;
        if (vv < 3) { v1 = vx(c, vv); v2 = vy(c, vv); v3 = vz(c, vv); }
        else { v1 = ir(c, 1); v2 = ir(c, 2); v3 = ir(c, 3); }
        if (tv == 0) { t1 = (int32_t)C[TRX]; t2 = (int32_t)C[TRY]; t3 = (int32_t)C[TRZ]; }
        else if (tv == 1) { t1 = (int32_t)C[RBK]; t2 = (int32_t)C[GBK]; t3 = (int32_t)C[BBK]; }
        else if (tv == 2) { t1 = (int32_t)C[RFC]; t2 = (int32_t)C[GFC]; t3 = (int32_t)C[BFC]; }
        if (mx == 3) {                                                   /* garbage matrix (hardware bug) */
            int32_t r = (D[RGBC] & 0xFF) << 4, rt13 = lo16(C[RT1]), rt22 = lo16(C[RT2]);
            set_mac(c, 1, ((int64_t)t1 << 12) - M(r, v1) + M(r, v2) + M(ir(c, 0), v3), shift);
            set_mac(c, 2, ((int64_t)t2 << 12) + M(rt13, v1 + v2 + v3), shift);
            set_mac(c, 3, ((int64_t)t3 << 12) + M(rt22, v1 + v2 + v3), shift);
            macs_to_irs(c, lm);
        } else {
            mul_mat_vec(c, mx == 0 ? RT0 : mx == 1 ? L0 : LR0, v1, v2, v3, t1, t2, t3, sf, lm);
        }
        break;
    }
    case 0x13: ncx(c, 0, sf, lm, 2); break;                              /* NCDS */
    case 0x16: ncx(c, 0, sf, lm, 2); ncx(c, 1, sf, lm, 2); ncx(c, 2, sf, lm, 2); break;   /* NCDT */
    case 0x1B: ncx(c, 0, sf, lm, 1); break;                              /* NCCS */
    case 0x3F: ncx(c, 0, sf, lm, 1); ncx(c, 1, sf, lm, 1); ncx(c, 2, sf, lm, 1); break;   /* NCCT */
    case 0x1E: ncx(c, 0, sf, lm, 0); break;                              /* NCS */
    case 0x20: ncx(c, 0, sf, lm, 0); ncx(c, 1, sf, lm, 0); ncx(c, 2, sf, lm, 0); break;   /* NCT */
    case 0x14: case 0x1C: {                                              /* CDP / CC */
        mul_mat_vec(c, LR0, ir(c, 1), ir(c, 2), ir(c, 3), (int32_t)C[RBK], (int32_t)C[GBK], (int32_t)C[BBK], sf, lm);
        int32_t r = D[RGBC] & 0xFF, g = (D[RGBC] >> 8) & 0xFF, b = (D[RGBC] >> 16) & 0xFF;
        int32_t m1 = (r * ir(c, 1)) << 4, m2 = (g * ir(c, 2)) << 4, m3 = (b * ir(c, 3)) << 4;
        if ((insn & 63) == 0x14) depth_cue_from(c, m1, m2, m3, sf, lm);
        else { set_mac(c, 1, m1, shift); set_mac(c, 2, m2, shift); set_mac(c, 3, m3, shift); macs_to_irs(c, lm); }
        push_color(c);
        break;
    }
    case 0x28:                                                           /* SQR */
        set_mac(c, 1, M(ir(c, 1), ir(c, 1)), shift);
        set_mac(c, 2, M(ir(c, 2), ir(c, 2)), shift);
        set_mac(c, 3, M(ir(c, 3), ir(c, 3)), shift);
        macs_to_irs(c, lm);
        break;
    case 0x29: {                                                         /* DCPL */
        int32_t r = D[RGBC] & 0xFF, g = (D[RGBC] >> 8) & 0xFF, b = (D[RGBC] >> 16) & 0xFF;
        depth_cue_from(c, (r * ir(c, 1)) << 4, (g * ir(c, 2)) << 4, (b * ir(c, 3)) << 4, sf, lm);
        push_color(c);
        break;
    }
    case 0x2D: {                                                         /* AVSZ3 */
        int64_t v = M((int16_t)C[ZSF3], D[SZ1] + D[SZ2] + D[SZ3]);
        set_mac0(c, v);
        int64_t o = v >> 12;
        if (o < 0) { o = 0; g_flag |= 1u << 18; } else if (o > 0xFFFF) { o = 0xFFFF; g_flag |= 1u << 18; }
        D[OTZ] = (uint32_t)o;
        break;
    }
    case 0x2E: {                                                         /* AVSZ4 */
        int64_t v = M((int16_t)C[ZSF4], D[SZ0] + D[SZ1] + D[SZ2] + D[SZ3]);
        set_mac0(c, v);
        int64_t o = v >> 12;
        if (o < 0) { o = 0; g_flag |= 1u << 18; } else if (o > 0xFFFF) { o = 0xFFFF; g_flag |= 1u << 18; }
        D[OTZ] = (uint32_t)o;
        break;
    }
    case 0x3D:                                                           /* GPF */
        set_mac(c, 1, M(ir(c, 0), ir(c, 1)), shift);
        set_mac(c, 2, M(ir(c, 0), ir(c, 2)), shift);
        set_mac(c, 3, M(ir(c, 0), ir(c, 3)), shift);
        macs_to_irs(c, lm);
        push_color(c);
        break;
    case 0x3E:                                                           /* GPL */
        set_mac(c, 1, (shift ? ((int64_t)(int32_t)D[MAC1] << 12) : (int64_t)(int32_t)D[MAC1]) + M(ir(c, 0), ir(c, 1)), shift);
        set_mac(c, 2, (shift ? ((int64_t)(int32_t)D[MAC2] << 12) : (int64_t)(int32_t)D[MAC2]) + M(ir(c, 0), ir(c, 2)), shift);
        set_mac(c, 3, (shift ? ((int64_t)(int32_t)D[MAC3] << 12) : (int64_t)(int32_t)D[MAC3]) + M(ir(c, 0), ir(c, 3)), shift);
        macs_to_irs(c, lm);
        push_color(c);
        break;
    default: {
        static uint8_t seen[64];
        if (!seen[insn & 63]) { seen[insn & 63] = 1; logf_("GTE: unknown command %02x\n", (unsigned)(insn & 63)); }
        break;
    }
    }
    if (g_flag & 0x7F87E000u) g_flag |= 0x80000000u;
    C[FLAG] = g_flag;
}

/* ---- register transfers ---------------------------------------------------------------------------------- */

uint32_t gte_read_data_slow(PsxCpu *c, int reg)
{
    switch (reg) {
    case VZ0: case VZ1: case VZ2: case IR0: case IR1: case IR2: case IR3:
        return (uint32_t)(int32_t)(int16_t)D[reg];
    case OTZ: case SZ0: case SZ1: case SZ2: case SZ3:
        return D[reg] & 0xFFFF;
    case SXYP:
        return D[SXY2];
    case IRGB: case ORGB: {
        int32_t r = (int16_t)D[IR1] >> 7, g = (int16_t)D[IR2] >> 7, b = (int16_t)D[IR3] >> 7;
        r = r < 0 ? 0 : r > 31 ? 31 : r;
        g = g < 0 ? 0 : g > 31 ? 31 : g;
        b = b < 0 ? 0 : b > 31 ? 31 : b;
        return (uint32_t)(r | (g << 5) | (b << 10));
    }
    }
    return D[reg];
}

void gte_write_data_slow(PsxCpu *c, int reg, uint32_t v)
{
    switch (reg) {
    case SXYP:
        D[SXY0] = D[SXY1]; D[SXY1] = D[SXY2]; D[SXY2] = v;
        return;
    case IRGB:
        D[IR1] = (v & 0x1F) << 7;
        D[IR2] = ((v >> 5) & 0x1F) << 7;
        D[IR3] = ((v >> 10) & 0x1F) << 7;
        D[IRGB] = v & 0x7FFF;
        return;
    case ORGB:
        return;
    case LZCS: {
        D[LZCS] = v;
        uint32_t x = (v & 0x80000000u) ? ~v : v;
        int n = 0;
        while (n < 32 && !(x & (0x80000000u >> n))) n++;
        D[LZCR] = (uint32_t)n;
        return;
    }
    case LZCR:
        return;
    }
    D[reg] = v;
}

uint32_t gte_read_ctrl_slow(PsxCpu *c, int reg)
{
    switch (reg) {
    case RT4: case L4: case LR4: case H: case DQA: case ZSF3: case ZSF4:
        return (uint32_t)(int32_t)(int16_t)C[reg];
    }
    return C[reg];
}

void gte_write_ctrl_slow(PsxCpu *c, int reg, uint32_t v)
{
    if (reg == FLAG) {
        v &= 0x7FFFF000u;
        if (v & 0x7F87E000u) v |= 0x80000000u;
    }
    C[reg] = v;
}

/* For the widescreen near-plane clipper: model -> view space with the current rotation/translation (sf = 1),
 * and the projection parameters (H, OFX/OFY in 16.16). */
void gte_view_space(PsxCpu *c, int x, int y, int z, int32_t out[3])
{
    for (int i = 0; i < 3; i++) {
        int64_t m = ((int64_t)(int32_t)C[TRX + i] << 12) + M(mat(c, RT0, i, 0), x) + M(mat(c, RT0, i, 1), y) +
                    M(mat(c, RT0, i, 2), z);
        out[i] = (int32_t)(m >> 12);
    }
}

void gte_screen_params(PsxCpu *c, int32_t *h, int32_t *ofx, int32_t *ofy)
{
    *h = (int32_t)(C[H] & 0xFFFF);
    *ofx = (int32_t)C[OFX];
    *ofy = (int32_t)C[OFY];
}
