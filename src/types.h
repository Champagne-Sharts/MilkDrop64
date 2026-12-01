#ifndef MD64_TYPES_H
#define MD64_TYPES_H
#include <stdint.h>
#include <stddef.h>
typedef uint8_t u8;   typedef int8_t s8;
typedef uint16_t u16; typedef int16_t s16;
typedef uint32_t u32; typedef int32_t s32;
typedef uint64_t u64; typedef int64_t s64;

#define SCR_W 320
#define SCR_H 240

/* clamp-safe float->int (VR4300 traps on NaN / out of range trunc.w.s) */
static inline int f2i(float f) {
    if (!(f > -1.0e9f)) return (f != f) ? 0 : -1000000000;
    if (f > 1.0e9f) return 1000000000;
    return (int)f;
}
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static inline float minf(float a, float b) { return a < b ? a : b; }
static inline float maxf(float a, float b) { return a > b ? a : b; }

#define HOT_WARP __attribute__((section(".text.hot.1")))
#define HOT_SHAPE __attribute__((section(".text.hot.2")))
#define HOT __attribute__((section(".text.hot.3")))
#define HOT_MESH __attribute__((section(".text.hot.4")))
#define NOINLINE __attribute__((noinline))
void *md_memset(void *d, int c, size_t n);
void *md_memcpy(void *d, const void *s, size_t n);
#endif
