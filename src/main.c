/* Início do jogo: liga os dispositivos, carrega o executável do pacote e roda o programa recompilado. */
#include <string.h>
#include "rt.h"
#include "game.h"
#include "gpu.h"
#include "cdrom.h"
#include "sio.h"
#include "card.h"
#include "spu.h"

#ifdef __DREAMCAST__
char g_basedir[256] = "/cd/";
#else
char g_basedir[256] = "";
#endif
#undef g_widescreen
#undef g_pgxp
int g_widescreen, g_hires, g_pgxp;
volatile int g_phase;
static PsxCpu g_cpu;

void gte_init(void);
void ge_mark_3d_precise(uint32_t xy, float x, float y, float z) { (void)xy; (void)x; (void)y; (void)z; }
void memprof_dump(void);

static int load_exe(void)
{
    static uint8_t hdr[2048];
    if (!pcd_read_data(NFS3_EXE_LBA, 1, hdr) || memcmp(hdr, "PS-X EXE", 8)) return 0;
    uint32_t pc0 = *(uint32_t *)(hdr + 0x10), taddr = *(uint32_t *)(hdr + 0x18), tsize = *(uint32_t *)(hdr + 0x1C);
    if (tsize > 0x1F0000 || (tsize & 2047)) return 0;
    if (!pcd_read_data(NFS3_EXE_LBA + 1, tsize / 2048, g_ram + (taddr & 0x1FFFFF))) return 0;
    logf_("%s: pc0=%08x text=%08x size=%08x\n", NFS3_EXE_NAME, (unsigned)pc0, (unsigned)taddr, (unsigned)tsize);
    return 1;
}

void game_main(void)
{
    gte_init();
#ifdef GTE_TEST
    { void gte_bench(void); gte_bench(); }
#endif
    gpu_init();
    io_init();
    pcd_init();
    sio_init();
    card_init();
    psx_spu_init();
    if (!load_exe()) fatal(0, "cannot load the game from " NFS3_PAK_NAME);
    memset(&g_cpu, 0, sizeof g_cpu);
    g_cpu.r[29] = 0x801FFF00u;
    g_cpu.cop0[12] = 0x40000401u;          /* SR: COP2, IEc, IM2 */
    /* entrada 6 da tabela C0 (tratador de exceções): a libapi lê dela o endereço que vai remendar */
    mem_w32(0x674u + 6 * 4, 0x00000C80u);
    mem_w32(0xC80u + 112, 0x3C1A0000u);
    mem_w32(0xC80u + 116, 0x375A1000u);
    run_program(&g_cpu);
    fatal(&g_cpu, "program finished");
}

/* ganchos do VSync do jogo (código gerado): tempo de trabalho por quadro */
uint32_t g_vs_n; uint64_t g_vs_work, g_vs_leave; int g_vs_wait;
void rt_vsync_enter(int waits) { g_vs_wait = waits; if (waits && g_vs_leave) { g_vs_work += now_us() - g_vs_leave; g_vs_n++; } }
void rt_vsync_leave(void) { if (g_vs_wait) g_vs_leave = now_us(); }
