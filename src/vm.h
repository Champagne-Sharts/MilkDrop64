#ifndef MD64_VM_H
#define MD64_VM_H
#include "types.h"
#include "vm_gen.h"

#define MB_SIZE 1024
typedef struct {
    const float *consts;
    float *mb;             /* megabuf for this preset (MB_SIZE) */
} VMEnv;

extern float vm_regs[100];
/* Run bytecode; vars = context variable array. Returns 0 ok, nonzero on fault (bad op / stack). */
int vm_run(const u8 *code, float *vars, const VMEnv *env);
float vm_rand(float n);

/* batch execution of per-vertex code (see vm.c) */
#define VM_MAX_LANES 224             /* mesh vertices (17 x 13) */
#define VM_MAX_LANES_VARS 64
typedef struct { int ok, nlane; u16 var[VM_MAX_LANES_VARS]; } VMBatch;
extern float vm_lane[VM_MAX_LANES_VARS][VM_MAX_LANES];
int vm_batch_prepare(const u8 *code, int nvars, const u16 *inputs, int ninputs, VMBatch *b);
int vm_batch_slot(const VMBatch *b, int var);
/* varying[slot] = 1: the caller filled vm_lane[slot] per lane; 0: the slot starts as vars[var] for all lanes */
void vm_run_batch(const u8 *code, const float *vars, const VMEnv *env, const VMBatch *b, int nlanes, const u8 *varying);
void vm_seed(u32 s);
#endif
