#include "types.h"
void *md_memset(void *d, int c, size_t n) {
    u8 *p = (u8 *)d;
    while (n && ((uintptr_t)p & 3)) { *p++ = (u8)c; n--; }
    u32 w = (u8)c; w |= w << 8; w |= w << 16;
    u32 *q = (u32 *)p;
    while (n >= 16) { q[0] = w; q[1] = w; q[2] = w; q[3] = w; q += 4; n -= 16; }
    while (n >= 4) { *q++ = w; n -= 4; }
    p = (u8 *)q;
    while (n--) *p++ = (u8)c;
    return d;
}
void *md_memcpy(void *d, const void *s, size_t n) {
    u8 *a = (u8 *)d; const u8 *b = (const u8 *)s;
    if ((((uintptr_t)a | (uintptr_t)b) & 3) == 0) {
        while (n >= 16) {
            ((u32 *)a)[0] = ((const u32 *)b)[0]; ((u32 *)a)[1] = ((const u32 *)b)[1];
            ((u32 *)a)[2] = ((const u32 *)b)[2]; ((u32 *)a)[3] = ((const u32 *)b)[3];
            a += 16; b += 16; n -= 16;
        }
    }
    while (n--) *a++ = *b++;
    return d;
}
#if defined(__mips__)
/* clang may emit calls to these */
void *memset(void *d, int c, size_t n) { return md_memset(d, c, n); }
void *memcpy(void *d, const void *s, size_t n) { return md_memcpy(d, s, n); }
void *memmove(void *d, const void *s, size_t n) {
    u8 *a = (u8 *)d; const u8 *b = (const u8 *)s;
    if (a < b) { while (n--) *a++ = *b++; }
    else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
#endif
