#ifndef MD64_RSP_SELFTEST_H
#define MD64_RSP_SELFTEST_H
#include "types.h"
/* RSP self-test (microcode rsp/selftest.S): input and output blocks and the CPU-side check. */
#define RSPST_IN_BYTES 256
#define RSPST_OUT_BYTES 512
#define RSPST_NTESTS 14
void rsp_selftest_make_input(u8 *in);                       /* deterministic test vectors */
/* returns a mask of failed tests: bit 0 = microcode did not finish, bits 1..13 = T1..T13 */
u32 rsp_selftest_check(const u8 *in, const u8 *out);
extern const char *const rsp_selftest_names[RSPST_NTESTS];
u32 rsp_selftest_run(void);                                 /* 0 = RSP matches; see check() */
#endif
