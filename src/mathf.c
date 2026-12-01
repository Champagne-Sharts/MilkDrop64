#include "types.h"
#include "mathf.h"

HOT float m_fabs(float x) { return x < 0 ? -x : x; }

HOT float m_floor(float x) {
    if (!(x > -8388608.0f && x < 8388608.0f)) return (x != x) ? 0.0f : x; /* already integral / NaN */
    int i = (int)x;
    float f = (float)i;
    return (f > x) ? f - 1.0f : f;
}
float m_ceil(float x) { return -m_floor(-x); }

HOT float m_sqrt(float x) {
    if (!(x > 0.0f)) return 0.0f;
#if defined(__mips__)
    return __builtin_sqrtf(x);
#else
    /* Newton from a bit-hack seed: plenty accurate, matches hardware closely */
    union { float f; u32 i; } u; u.f = x;
    u.i = 0x1fbd1df5 + (u.i >> 1);
    float y = u.f;
    y = 0.5f * (y + x / y);
    y = 0.5f * (y + x / y);
    y = 0.5f * (y + x / y);
    return y;
#endif
}

/* sin/cos: reduce to [-pi, pi], then to [-pi/2, pi/2], odd polynomial */
HOT static float sin_core(float x) {          /* |x| <= pi/2 */
    float x2 = x * x;
    return x * (1.0f + x2 * (-0.16666667f + x2 * (0.0083333310f + x2 * (-0.00019840874f + x2 * 2.7525562e-6f))));
}
HOT float m_sin(float x) {
    if (!(x > -1.0e6f && x < 1.0e6f)) return 0.0f;
    float k = m_floor(x * 0.15915494f + 0.5f);
    x -= k * 6.2831853f;                  /* now in [-pi, pi] */
    if (x > 1.5707963f) x = 3.1415927f - x;
    else if (x < -1.5707963f) x = -3.1415927f - x;
    return sin_core(x);
}
HOT float m_cos(float x) { return m_sin(x + 1.5707963f); }
float m_tan(float x) {
    float c = m_cos(x);
    if (c > -1e-6f && c < 1e-6f) c = (c < 0) ? -1e-6f : 1e-6f;
    return m_sin(x) / c;
}

HOT static float atan_core(float x) {          /* |x| <= 1 */
    float x2 = x * x;
    return x * (0.99997726f + x2 * (-0.33262347f + x2 * (0.19354346f + x2 * (-0.11643287f + x2 * (0.05265332f + x2 * -0.01172120f)))));
}
float m_atan(float x) {
    if (x != x) return 0;
    if (x > 1.0f) return 1.5707963f - atan_core(1.0f / x);
    if (x < -1.0f) return -1.5707963f - atan_core(1.0f / x);
    return atan_core(x);
}
HOT float m_atan2(float y, float x) {
    if (x == 0.0f && y == 0.0f) return 0.0f;
    float ax = m_fabs(x), ay = m_fabs(y), a;
    if (ax >= ay) a = atan_core(ay / ax);
    else a = 1.5707963f - atan_core(ax / ay);
    if (x < 0) a = 3.1415927f - a;
    return (y < 0) ? -a : a;
}
float m_asin(float x) { x = clampf(x, -1, 1); return m_atan2(x, m_sqrt(1.0f - x * x)); }
float m_acos(float x) { x = clampf(x, -1, 1); return m_atan2(m_sqrt(1.0f - x * x), x); }

HOT float m_exp(float x) {
    if (x != x) return 0;
    if (x > 80.0f) x = 80.0f;
    if (x < -80.0f) return 0.0f;
    float k = m_floor(x * 1.4426950f + 0.5f);
    float r = x - k * 0.69314718f;
    float p = 1.0f + r * (1.0f + r * (0.5f + r * (0.16666667f + r * (0.041666667f + r * 0.0083333333f))));
    union { float f; u32 i; } u;
    int ik = (int)k;
    u.i = (u32)(ik + 127) << 23;
    return p * u.f;
}
HOT float m_log(float x) {
    if (!(x > 0.0f)) return -80.0f;   /* eel-friendly: avoid -inf */
    union { float f; u32 i; } u; u.f = x;
    int e = (int)((u.i >> 23) & 0xff) - 127;
    u.i = (u.i & 0x007fffff) | 0x3f800000;  /* m in [1,2) */
    float m = u.f;
    if (m > 1.41421356f) { m *= 0.5f; e++; }
    float t = (m - 1.0f) / (m + 1.0f), t2 = t * t;
    float l = 2.0f * t * (1.0f + t2 * (0.33333333f + t2 * (0.2f + t2 * (0.14285714f + t2 * 0.11111111f))));
    return l + (float)e * 0.69314718f;
}
HOT float m_pow(float x, float y) {
    if (y == 0.0f) return 1.0f;
    if (x == 0.0f) return 0.0f;
    if (x < 0.0f) {
        float fy = m_floor(y);
        if (fy != y) return 0.0f;           /* undefined for fractional powers */
        float r = m_exp(y * m_log(-x));
        int iy = f2i(fy);
        return (iy & 1) ? -r : r;
    }
    return m_exp(y * m_log(x));
}
float m_fmod(float x, float y) {
    if (y == 0.0f) return 0.0f;
    float q = x / y;
    if (!(q > -8388608.0f && q < 8388608.0f)) return 0.0f;
    q = (q < 0) ? m_ceil(q) : m_floor(q);
    return x - q * y;
}
