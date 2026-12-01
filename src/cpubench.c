/* CPU timing tests for the benchmark screen's second page. Each test isolates one kind of work
   (FPU latency, memory, cache misses, the engine's own mesh and warp code) so that a photo of
   the console's numbers can be compared with the test emulator's model of the same ROM. */
#include "cpubench.h"
#include "plat.h"
#include "engine.h"
#include "mathf.h"

const char *const g_cpub_names[CPUB_N] = {
    "INT ADD DEP", "FADD DEP", "FADD INDEP", "FMUL DEP", "FMUL INDEP", "FDIV DEP", "FLOAT ARRAY OP",
    "DCACHE MISS", "DIRTY MISS", "MISS+RDP BUSY", "ICACHE MISS", "SIN CALL",
    "MESH BATCH", "MESH SCALAR", "WARP ZOOMOUT" };
/* 1 = cycles per operation, 0 = milliseconds */
const unsigned char g_cpub_cyc[CPUB_N] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0 };

#define CYC(t) ((float)(s32)(t) * 2.0f)          /* COUNT runs at half the CPU clock */
#define MS(t) ((float)(s32)(t) * (1000.0f / (float)(s32)TICKS_PER_SEC))

#if defined(__mips__)
#define R8(x) x "\n" x "\n" x "\n" x "\n" x "\n" x "\n" x "\n" x "\n"
__attribute__((noinline)) static u32 k_int_dep(int n) {
    u32 a = 1, b = 3, t0 = plat_ticks();
    for (int i = 0; i < n; i++) __asm__ volatile(R8("addu %0, %0, %1") : "+r"(a) : "r"(b));
    u32 t = plat_ticks() - t0; __asm__ volatile("" ::"r"(a)); return t;
}
__attribute__((noinline)) static u32 k_fadd_dep(int n) {
    float a = 1.0f, b = 1.0e-7f; u32 t0 = plat_ticks();
    for (int i = 0; i < n; i++) __asm__ volatile(R8("add.s %0, %0, %1") : "+f"(a) : "f"(b));
    u32 t = plat_ticks() - t0; __asm__ volatile("" ::"f"(a)); return t;
}
__attribute__((noinline)) static u32 k_fmul_dep(int n) {
    float a = 1.0f, b = 1.0000001f; u32 t0 = plat_ticks();
    for (int i = 0; i < n; i++) __asm__ volatile(R8("mul.s %0, %0, %1") : "+f"(a) : "f"(b));
    u32 t = plat_ticks() - t0; __asm__ volatile("" ::"f"(a)); return t;
}
__attribute__((noinline)) static u32 k_fdiv_dep(int n) {
    float a = 1.0f, b = 1.0000001f; u32 t0 = plat_ticks();
    for (int i = 0; i < n; i++) __asm__ volatile(R8("div.s %0, %0, %1") : "+f"(a) : "f"(b));
    u32 t = plat_ticks() - t0; __asm__ volatile("" ::"f"(a)); return t;
}
#define INDEP(op) \
    float a0 = 1, a1 = 1, a2 = 1, a3 = 1, a4 = 1, a5 = 1, a6 = 1, a7 = 1, b = 1.0000001f; u32 t0 = plat_ticks(); \
    for (int i = 0; i < n; i++) __asm__ volatile( \
        op " %0, %0, %8\n" op " %1, %1, %8\n" op " %2, %2, %8\n" op " %3, %3, %8\n" \
        op " %4, %4, %8\n" op " %5, %5, %8\n" op " %6, %6, %8\n" op " %7, %7, %8\n" \
        : "+f"(a0), "+f"(a1), "+f"(a2), "+f"(a3), "+f"(a4), "+f"(a5), "+f"(a6), "+f"(a7) : "f"(b)); \
    u32 t = plat_ticks() - t0; __asm__ volatile("" ::"f"(a0), "f"(a1), "f"(a2), "f"(a3), "f"(a4), "f"(a5), "f"(a6), "f"(a7)); return t;
__attribute__((noinline)) static u32 k_fadd_indep(int n) { INDEP("add.s") }
__attribute__((noinline)) static u32 k_fmul_indep(int n) { INDEP("mul.s") }
/* 32 KB of straight-line code: twice the I-cache, so every 32-byte line misses each call */
extern void cpub_bigcode(void);
__asm__(".pushsection .text\n .set push\n .set noreorder\n .globl cpub_bigcode\n .align 5\ncpub_bigcode:\n"
        " .rept 8190\n nop\n .endr\n jr $ra\n nop\n .set pop\n .popsection\n");
#else
static u32 k_int_dep(int n) { volatile u32 a = 1; for (int i = 0; i < n * 8; i++) a += 3; return (u32)n * 4; }
static u32 k_fadd_dep(int n) { volatile float a = 1; for (int i = 0; i < n * 8; i++) a += 1e-7f; return (u32)n * 12; }
static u32 k_fmul_dep(int n) { return (u32)n * 20; }
static u32 k_fdiv_dep(int n) { return (u32)n * 116; }
static u32 k_fadd_indep(int n) { return (u32)n * 12; }
static u32 k_fmul_indep(int n) { return (u32)n * 20; }
static void cpub_bigcode(void) {}
#endif

static float fa[224], fb[224], fc[224];
__attribute__((noinline)) static u32 k_array(int reps) {       /* the batch VM's inner loop shape */
    for (int l = 0; l < 224; l++) { fa[l] = (float)l; fb[l] = 0.5f; }
    u32 t0 = plat_ticks();
    for (int r = 0; r < reps; r++) {
        float *d = fc; const float *x = fa, *y = fb;
        for (int l = 0; l < 224; l++) d[l] = x[l] * y[l] + d[l];
        __asm__ volatile("" ::: "memory");
    }
    return plat_ticks() - t0;
}
#define MISS_BYTES (128u * 1024u)
#if !defined(__mips__)
static u32 k_miss_read(void) { return MISS_BYTES / 16 * 30; }      /* host build: no RDRAM at 0x80000000 */
static u32 k_miss_dirty(void) { return MISS_BYTES / 16 * 30; }
#else
__attribute__((noinline)) static u32 k_miss_read(void) {
    volatile u32 *p = (volatile u32 *)(uintptr_t)(0x80000000u | plat_scratch_phys());
    u32 s = 0;
    for (u32 i = 0; i < MISS_BYTES / 4; i += 4) s += p[i];          /* pass 1: evict whatever was cached */
    u32 t0 = plat_ticks();
    for (u32 i = 0; i < MISS_BYTES / 4; i += 4) s += p[i];
    u32 t = plat_ticks() - t0;
    __asm__ volatile("" ::"r"(s));
    return t;
}
__attribute__((noinline)) static u32 k_miss_dirty(void) {
    volatile u32 *p = (volatile u32 *)(uintptr_t)(0x80000000u | plat_scratch_phys());
    for (u32 i = 0; i < MISS_BYTES / 4; i += 4) p[i] = p[i];        /* contents kept; lines left dirty */
    u32 t0 = plat_ticks();
    for (u32 i = 0; i < MISS_BYTES / 4; i += 4) p[i] = p[i];        /* each miss also writes one back */
    return plat_ticks() - t0;
}
#endif
__attribute__((noinline)) static u32 k_sin(int n) {
    float s = 0, x = 0.1f; u32 t0 = plat_ticks();
    for (int i = 0; i < n; i++) { s += m_sin(x); x += 0.37f; }
    u32 t = plat_ticks() - t0;
    union { float f; u32 u; } q; q.f = s; __asm__ volatile("" ::"r"(q.u));
    return t;
}

/* the mesh test always uses the same visualization, wherever it sits in the bank */
static int cpub_find_preset(void) {
    static const char key[] = CPUB_MESH_NAME;
    for (int i = 0; i < engine_count(); i++) {
        const char *n = engine_name(i);
        for (const char *p = n; *p; p++) {
            int k = 0; while (key[k] && p[k] == key[k]) k++;
            if (!key[k]) return i;
        }
    }
    return 0;
}
void cpubench_run(int fb32, float *out) {
    const int N = 1024;                                          /* x8 instructions */
    out[0] = CYC(k_int_dep(N)) / (N * 8.0f);
    out[1] = CYC(k_fadd_dep(N)) / (N * 8.0f);
    out[2] = CYC(k_fadd_indep(N)) / (N * 8.0f);
    out[3] = CYC(k_fmul_dep(N)) / (N * 8.0f);
    out[4] = CYC(k_fmul_indep(N)) / (N * 8.0f);
    out[5] = CYC(k_fdiv_dep(N / 8)) / (N * 1.0f);
    out[6] = CYC(k_array(64)) / (64.0f * 224.0f);                /* per element */
    out[7] = CYC(k_miss_read()) / (float)(MISS_BYTES / 16);       /* per line */
    out[8] = CYC(k_miss_dirty()) / (float)(MISS_BYTES / 16);
    engine_rdp_busy_start(fb32);
    out[9] = CYC(k_miss_read()) / (float)(MISS_BYTES / 16);
    engine_rdp_busy_end();
    cpub_bigcode();
    { u32 t0 = plat_ticks(); cpub_bigcode(); u32 t = plat_ticks() - t0; out[10] = (CYC(t) - 8192.0f) / 1024.0f; }
    out[11] = CYC(k_sin(1024)) / 1024.0f;
    int ok, mp = cpub_find_preset();
    out[12] = engine_bench_mesh(mp, 0, &ok);
    out[13] = engine_bench_mesh(mp, 1, &ok);
    out[CPUB_N + 1] = (float)mp;
    out[CPUB_N] = (float)ok;
    out[14] = engine_bench_warp(fb32);
}
