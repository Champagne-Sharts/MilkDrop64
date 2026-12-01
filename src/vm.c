/* Stack VM for compiled MilkDrop equations (ns-eel subset). */
#include "vm.h"
#include "mathf.h"

float vm_regs[100];
static u32 rng = 0x1234567u;
void vm_seed(u32 s) { rng = s ? s : 1; }
float vm_rand(float n) {
    int ni = f2i(n);
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    if (ni < 1) return (float)(s32)(rng >> 8) * (1.0f / 16777216.0f);   /* rand(0/1) -> [0,1) */
    return (float)(s32)(rng % (u32)ni);
}

#define STACK 48
HOT_MESH int vm_run(const u8 *pc, float *v, const VMEnv *env) {
    float st[STACK];
    float *sp = st;          /* points at next free */
    const float *K = env->consts;
    int guard = 200000;      /* runaway-loop protection */
    for (;;) {
        if (--guard < 0) return 2;
        u8 op = *pc++;
        switch (op) {
        case OP_END: return 0;
        case OP_CONST: { u16 i = (u16)((pc[0] << 8) | pc[1]); pc += 2; *sp++ = K[i]; } break;
        case OP_LOAD: { u16 i = (u16)((pc[0] << 8) | pc[1]); pc += 2; *sp++ = v[i]; } break;
        case OP_STORE: { u16 i = (u16)((pc[0] << 8) | pc[1]); pc += 2; v[i] = sp[-1]; } break;
        case OP_GLOAD: { u16 i = (u16)((pc[0] << 8) | pc[1]); pc += 2; *sp++ = vm_regs[i % 100]; } break;
        case OP_GSTORE: { u16 i = (u16)((pc[0] << 8) | pc[1]); pc += 2; vm_regs[i % 100] = sp[-1]; } break;
        case OP_POP: sp--; break;
        case OP_DUP: sp[0] = sp[-1]; sp++; break;
        case OP_ADD: sp--; sp[-1] += sp[0]; break;
        case OP_SUB: sp--; sp[-1] -= sp[0]; break;
        case OP_MUL: sp--; sp[-1] *= sp[0]; break;
        case OP_DIV: sp--; sp[-1] = (sp[0] == 0.0f) ? 0.0f : sp[-1] / sp[0]; break;
        case OP_MOD: { sp--; int b = f2i(sp[0]), a = f2i(sp[-1]); sp[-1] = b ? (float)(a % b) : 0.0f; } break;
        case OP_NEG: sp[-1] = -sp[-1]; break;
        case OP_POW: sp--; sp[-1] = m_pow(sp[-1], sp[0]); break;
        case OP_BAND: sp--; sp[-1] = (float)(f2i(sp[-1]) & f2i(sp[0])); break;
        case OP_BOR: sp--; sp[-1] = (float)(f2i(sp[-1]) | f2i(sp[0])); break;
        case OP_EQ: sp--; sp[-1] = (m_fabs(sp[-1] - sp[0]) < 0.00001f) ? 1.0f : 0.0f; break;
        case OP_NE: sp--; sp[-1] = (m_fabs(sp[-1] - sp[0]) < 0.00001f) ? 0.0f : 1.0f; break;
        case OP_LT: sp--; sp[-1] = (sp[-1] < sp[0]) ? 1.0f : 0.0f; break;
        case OP_GT: sp--; sp[-1] = (sp[-1] > sp[0]) ? 1.0f : 0.0f; break;
        case OP_LE: sp--; sp[-1] = (sp[-1] <= sp[0]) ? 1.0f : 0.0f; break;
        case OP_GE: sp--; sp[-1] = (sp[-1] >= sp[0]) ? 1.0f : 0.0f; break;
        case OP_NOT: sp[-1] = (m_fabs(sp[-1]) < 0.00001f) ? 1.0f : 0.0f; break;
        case OP_JZ: { s16 o = (s16)((pc[0] << 8) | pc[1]); pc += 2; sp--; if (m_fabs(sp[0]) < 0.00001f) pc += o; } break;
        case OP_JMP: { s16 o = (s16)((pc[0] << 8) | pc[1]); pc += 2; pc += o; } break;
        case OP_MBLOAD: { int i = f2i(sp[-1] + 0.0001f); sp[-1] = (i >= 0 && i < MB_SIZE) ? env->mb[i] : 0.0f; } break;
        case OP_MBSTORE: { sp--; int i = f2i(sp[-1] + 0.0001f); if (i >= 0 && i < MB_SIZE) env->mb[i] = sp[0]; sp[-1] = sp[0]; } break;
        case OP_SIN: sp[-1] = m_sin(sp[-1]); break;
        case OP_COS: sp[-1] = m_cos(sp[-1]); break;
        case OP_TAN: sp[-1] = m_tan(sp[-1]); break;
        case OP_ASIN: sp[-1] = m_asin(sp[-1]); break;
        case OP_ACOS: sp[-1] = m_acos(sp[-1]); break;
        case OP_ATAN: sp[-1] = m_atan(sp[-1]); break;
        case OP_ATAN2: sp--; sp[-1] = m_atan2(sp[-1], sp[0]); break;
        case OP_SQR: sp[-1] *= sp[-1]; break;
        case OP_SQRT: sp[-1] = m_sqrt(m_fabs(sp[-1])); break;
        case OP_EXP: sp[-1] = m_exp(sp[-1]); break;
        case OP_LOG: sp[-1] = m_log(sp[-1]); break;
        case OP_LOG10: sp[-1] = m_log(sp[-1]) * 0.43429448f; break;
        case OP_ABS: sp[-1] = m_fabs(sp[-1]); break;
        case OP_MIN: sp--; sp[-1] = sp[-1] < sp[0] ? sp[-1] : sp[0]; break;
        case OP_MAX: sp--; sp[-1] = sp[-1] > sp[0] ? sp[-1] : sp[0]; break;
        case OP_SIGN: sp[-1] = sp[-1] > 0 ? 1.0f : (sp[-1] < 0 ? -1.0f : 0.0f); break;
        case OP_RAND: sp[-1] = vm_rand(sp[-1]); break;
        case OP_INT: { float f = sp[-1]; float r = m_floor(m_fabs(f)); sp[-1] = f < 0 ? -r : r; } break;
        case OP_FLOOR: sp[-1] = m_floor(sp[-1]); break;
        case OP_CEIL: sp[-1] = m_ceil(sp[-1]); break;
        case OP_BNOT: sp[-1] = (m_fabs(sp[-1]) < 0.00001f) ? 1.0f : 0.0f; break;
        case OP_EQUAL: sp--; sp[-1] = (m_fabs(sp[-1] - sp[0]) < 0.00001f) ? 1.0f : 0.0f; break;
        case OP_ABOVE: sp--; sp[-1] = (sp[-1] > sp[0]) ? 1.0f : 0.0f; break;
        case OP_BELOW: sp--; sp[-1] = (sp[-1] < sp[0]) ? 1.0f : 0.0f; break;
        case OP_SIGMOID: { sp--; float t = 1.0f + m_exp(-sp[-1] * sp[0]); sp[-1] = (m_fabs(t) > 0.00001f) ? 1.0f / t : 0.0f; } break;
        case OP_INVSQRT: { float s = m_sqrt(m_fabs(sp[-1])); sp[-1] = s > 0 ? 1.0f / s : 0.0f; } break;
        default: return 1;
        }
        if (sp < st || sp >= st + STACK - 2) return 3;
        /* NaN/inf scrub on top of stack keeps hardware float->int helpers safe */
        if (sp > st) { float t = sp[-1]; if (!(t > -1.0e18f && t < 1.0e18f)) sp[-1] = (t != t) ? 0.0f : (t > 0 ? 1.0e18f : -1.0e18f); }
    }
}

/* ------------------------------------------------------------------ batch (all mesh vertices at once)
   Per-pixel code runs once per mesh vertex. Instead of interpreting the program 100-200 times, the
   batch VM executes each instruction for every vertex ("lane") before moving to the next one, so
   decoding and dispatch happen once per instruction. Branches (if, &&, ||) run their two sides on
   the lanes that take them. Programs that need strict vertex order (loops, writes to reg00-99 or
   megabuf, variables carried from one vertex to the next) keep the scalar VM. */
#define BSTACK 40
static float bst[BSTACK][VM_MAX_LANES];
float vm_lane[VM_MAX_LANES_VARS][VM_MAX_LANES];
static const VMBatch *bb_info; static const float *bb_v, *bb_K; static const VMEnv *bb_env;
static s16 bb_slot[2048];

static int op_args(u8 op) { return (op == OP_CONST || op == OP_LOAD || op == OP_STORE || op == OP_GLOAD || op == OP_GSTORE || op == OP_JZ || op == OP_JMP) ? 2 : 0; }
static int op_effect(u8 op) {
    switch (op) {
    case OP_CONST: case OP_LOAD: case OP_GLOAD: case OP_DUP: return 1;
    case OP_STORE: case OP_GSTORE: case OP_JMP: case OP_END: return 0;
    case OP_POP: case OP_JZ: return -1;
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: case OP_POW: case OP_BAND: case OP_BOR:
    case OP_EQ: case OP_NE: case OP_LT: case OP_GT: case OP_LE: case OP_GE: case OP_ATAN2: case OP_MIN: case OP_MAX:
    case OP_EQUAL: case OP_ABOVE: case OP_BELOW: case OP_SIGMOID: case OP_MBSTORE: return -1;
    default: return 0;
    }
}
/* Decide whether a program can run batched. inputs[] = variables the caller sets per vertex (or
   resets to a base value) before each run; reading those before writing them is fine. */
int vm_batch_prepare(const u8 *code, int nvars, const u16 *inputs, int ninputs, VMBatch *b) {
    b->ok = 0; b->nlane = 0;
    if (!code || code[0] == OP_END || nvars > 2048) return 0;
    static u8 state[2048];                   /* 1 = input, 2 = written so far */
    for (int i = 0; i < nvars; i++) state[i] = 0;
    for (int i = 0; i < ninputs; i++) if (inputs[i] < nvars) state[inputs[i]] = 1;
    int depth = 0, maxd = 0;
    for (const u8 *pc = code; *pc != OP_END; ) {
        u8 op = *pc++;
        if (op > OP_INVSQRT) return 0;
        int a = op_args(op); u16 arg = a ? (u16)((pc[0] << 8) | pc[1]) : 0; pc += a;
        if (op == OP_GSTORE || op == OP_MBSTORE) return 0;
        if (op == OP_JMP || op == OP_JZ) {
            s16 o = (s16)arg;
            if (o < 0) return 0;                  /* loops */
            if (op == OP_JZ) {                    /* must be "JZ else; then...; JMP end; else...; end" */
                const u8 *x = pc + o;
                if (o < 3 || x[-3] != OP_JMP) return 0;
                if ((s16)((x[-2] << 8) | x[-1]) < 0) return 0;
            }
        }
        if (op == OP_LOAD) {
            if (arg >= nvars) return 0;
            if (state[arg] == 0) state[arg] = 3;  /* read before any write: uniform unless written later */
        }
        if (op == OP_STORE) {
            if (arg >= nvars) return 0;
            if (state[arg] == 3) return 0;        /* read before written, then written: carried between vertices */
            if (state[arg] != 1) state[arg] = 2;
            if (state[arg] == 1) state[arg] = 4;  /* input that the program also writes */
        }
        depth += op_effect(op);
        if (depth < 0) return 0;
        if (depth > maxd) maxd = depth;
    }
    if (maxd >= BSTACK - 2) return 0;
    /* lanes: inputs and every written variable */
    for (int i = 0; i < nvars; i++) {
        if (state[i] == 1 || state[i] == 2 || state[i] == 4) {
            if (b->nlane >= VM_MAX_LANES_VARS) return 0;
            b->var[b->nlane++] = (u16)i;
        }
    }
    b->ok = 1;
    return 1;
}
int vm_batch_slot(const VMBatch *b, int var) {
    for (int i = 0; i < b->nlane; i++) if (b->var[i] == var) return i;
    return -1;
}

#define FIN(x) ((x) > -1.0e18f && (x) < 1.0e18f ? (x) : ((x) != (x) ? 0.0f : ((x) > 0 ? 1.0e18f : -1.0e18f)))
/* Each stack slot and each lane variable is either "uniform" (one value for every lane, e.g. any
   expression of time/bass/constants) or per-lane. Uniform work is done once instead of per vertex,
   and a branch on a uniform condition runs only the side that is taken. */
static u8 su[BSTACK]; static float sv_[BSTACK];
static u8 vu[VM_MAX_LANES_VARS]; static float vval[VM_MAX_LANES_VARS];
static int bb_nl;
static void mat_slot(int s, const u8 *act, int na) { if (su[s]) { float c = sv_[s]; float *d = bst[s]; for (int k = 0; k < na; k++) d[act[k]] = c; su[s] = 0; } }
static void mat_var(int s) { if (vu[s]) { float c = vval[s]; float *d = vm_lane[s]; for (int l = 0; l < bb_nl; l++) d[l] = c; vu[s] = 0; } }
static float bin_s(u8 op, float A, float B) {
    float r;
    switch (op) {
    case OP_ADD: return A + B;
    case OP_SUB: return A - B;
    case OP_MUL: return A * B;
    case OP_DIV: r = B == 0.0f ? 0.0f : A / B; break;
    case OP_MOD: { float A1 = FIN(A), B1 = FIN(B); r = f2i(B1) ? (float)(f2i(A1) % f2i(B1)) : 0.0f; } break;
    case OP_POW: r = m_pow(A, B); break;
    case OP_BAND: { float A1 = FIN(A), B1 = FIN(B); r = (float)(f2i(A1) & f2i(B1)); } break;
    case OP_BOR: { float A1 = FIN(A), B1 = FIN(B); r = (float)(f2i(A1) | f2i(B1)); } break;
    case OP_EQ: case OP_EQUAL: return m_fabs(A - B) < 0.00001f ? 1.0f : 0.0f;
    case OP_NE: return m_fabs(A - B) < 0.00001f ? 0.0f : 1.0f;
    case OP_LT: case OP_BELOW: return A < B ? 1.0f : 0.0f;
    case OP_GT: case OP_ABOVE: return A > B ? 1.0f : 0.0f;
    case OP_LE: return A <= B ? 1.0f : 0.0f;
    case OP_GE: return A >= B ? 1.0f : 0.0f;
    case OP_ATAN2: r = m_atan2(A, B); break;
    case OP_MIN: return A < B ? A : B;
    case OP_MAX: return A > B ? A : B;
    case OP_SIGMOID: { float t = 1.0f + m_exp(-A * B); r = (m_fabs(t) > 0.00001f) ? 1.0f / t : 0.0f; } break;
    default: return 0.0f;
    }
    return FIN(r);
}
static float un_s(u8 op, float A) {
    float r;
    switch (op) {
    case OP_NEG: return -A;
    case OP_NOT: case OP_BNOT: return m_fabs(A) < 0.00001f ? 1.0f : 0.0f;
    case OP_SIN: return m_sin(FIN(A));
    case OP_COS: return m_cos(FIN(A));
    case OP_TAN: r = m_tan(A); break;
    case OP_ASIN: r = m_asin(A); break;
    case OP_ACOS: r = m_acos(A); break;
    case OP_ATAN: return m_atan(A);
    case OP_SQR: return A * A;
    case OP_SQRT: return m_sqrt(m_fabs(A));
    case OP_EXP: r = m_exp(A); break;
    case OP_LOG: r = m_log(A); break;
    case OP_LOG10: r = m_log(A) * 0.43429448f; break;
    case OP_ABS: return m_fabs(A);
    case OP_SIGN: return A > 0 ? 1.0f : (A < 0 ? -1.0f : 0.0f);
    case OP_RAND: r = vm_rand(FIN(A)); break;
    case OP_INT: { float r0 = m_floor(m_fabs(FIN(A))); return A < 0 ? -r0 : r0; }
    case OP_FLOOR: return m_floor(FIN(A));
    case OP_CEIL: return m_ceil(FIN(A));
    case OP_INVSQRT: { float s0 = m_sqrt(m_fabs(A)); r = s0 > 0 ? 1.0f / s0 : 0.0f; } break;
    case OP_MBLOAD: { float A1 = FIN(A); int i0 = f2i(A1 + 0.0001f); r = (i0 >= 0 && i0 < MB_SIZE) ? bb_env->mb[i0] : 0.0f; } break;
    default: return 0.0f;
    }
    return FIN(r);
}
#define LOOP for (int k = 0; k < na; k++) { int l = act[k];
#define END1 }
/* runs [pc, end) on lanes act[0..na); full = act covers every lane; sp = depth on entry; returns depth */
static int bexec(const u8 *pc, const u8 *end, const u8 *act, int na, int full, int sp) {
    while (pc < end) {
        u8 op = *pc++;
        switch (op) {
        case OP_END: return sp;
        case OP_CONST: su[sp] = 1; sv_[sp] = bb_K[(pc[0] << 8) | pc[1]]; pc += 2; sp++; break;
        case OP_GLOAD: su[sp] = 1; sv_[sp] = vm_regs[((pc[0] << 8) | pc[1]) % 100]; pc += 2; sp++; break;
        case OP_LOAD: { int i = (pc[0] << 8) | pc[1]; pc += 2; int s = bb_slot[i];
            if (s < 0) { su[sp] = 1; sv_[sp] = bb_v[i]; }
            else if (vu[s]) { su[sp] = 1; sv_[sp] = vval[s]; }
            else { su[sp] = 0; float *d = bst[sp]; const float *src = vm_lane[s]; LOOP d[l] = src[l]; END1 }
            sp++; } break;
        case OP_STORE: { int i = (pc[0] << 8) | pc[1]; pc += 2; int s = bb_slot[i];
            if (su[sp - 1]) {
                float r = FIN(sv_[sp - 1]); sv_[sp - 1] = r;
                if (full) { vu[s] = 1; vval[s] = r; }
                else { mat_var(s); float *dst = vm_lane[s]; LOOP dst[l] = r; END1 }
            } else {
                if (!full) mat_var(s); else vu[s] = 0;
                float *dst = vm_lane[s]; float *src = bst[sp - 1];
                LOOP float r = src[l]; r = FIN(r); src[l] = r; dst[l] = r; END1
            } } break;
        case OP_POP: sp--; break;
        case OP_DUP: su[sp] = su[sp - 1]; sv_[sp] = sv_[sp - 1];
            if (!su[sp]) { float *d = bst[sp], *s = bst[sp - 1]; LOOP d[l] = s[l]; END1 }
            sp++; break;
        case OP_JMP: { s16 o = (s16)((pc[0] << 8) | pc[1]); pc += 2 + o; } break;
        case OP_JZ: {
            s16 o = (s16)((pc[0] << 8) | pc[1]); pc += 2;
            const u8 *x = pc + o; const u8 *y = x + (s16)((x[-2] << 8) | x[-1]);
            sp--;
            if (su[sp]) {                                   /* same answer for every lane */
                float r = sv_[sp]; int t = (r > -1.0e18f && r < 1.0e18f) && !(m_fabs(r) < 0.00001f);
                if (!t) pc = x;                              /* else side; the then side ends with JMP to y */
                break;
            }
            u8 ta[VM_MAX_LANES], fa[VM_MAX_LANES]; int nt = 0, nf = 0;
            const float *c = bst[sp];
            LOOP float r = c[l]; if (!(r > -1.0e18f && r < 1.0e18f) || m_fabs(r) < 0.00001f) fa[nf++] = (u8)l; else ta[nt++] = (u8)l; END1
            int s1 = sp;
            if (nt) { s1 = bexec(pc, x - 3, ta, nt, full && nf == 0, sp); if (nf && s1 > sp) mat_slot(sp, ta, nt); }
            if (nf) { s1 = bexec(x, y, fa, nf, full && nt == 0, sp); if (nt && s1 > sp) mat_slot(sp, fa, nf); }
            sp = s1; pc = y;
            } break;
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: case OP_POW: case OP_BAND: case OP_BOR:
        case OP_EQ: case OP_EQUAL: case OP_NE: case OP_LT: case OP_BELOW: case OP_GT: case OP_ABOVE: case OP_LE: case OP_GE:
        case OP_ATAN2: case OP_MIN: case OP_MAX: case OP_SIGMOID: {
            sp--;
            int a = sp - 1, b = sp;
            if (su[a] && su[b]) { sv_[a] = bin_s(op, sv_[a], sv_[b]); break; }
            float *A = bst[a]; const float *B = bst[b];
            if (su[a]) { float c = sv_[a]; su[a] = 0;           /* uniform op varying */
                switch (op) {
                case OP_ADD: LOOP A[l] = c + B[l]; END1 break;
                case OP_SUB: LOOP A[l] = c - B[l]; END1 break;
                case OP_MUL: LOOP A[l] = c * B[l]; END1 break;
                default: LOOP A[l] = bin_s(op, c, B[l]); END1 break;
                }
            } else if (su[b]) { float c = sv_[b];              /* varying op uniform */
                switch (op) {
                case OP_ADD: LOOP A[l] = A[l] + c; END1 break;
                case OP_SUB: LOOP A[l] = A[l] - c; END1 break;
                case OP_MUL: LOOP A[l] = A[l] * c; END1 break;
                default: LOOP A[l] = bin_s(op, A[l], c); END1 break;
                }
            } else {
                switch (op) {
                case OP_ADD: LOOP A[l] = A[l] + B[l]; END1 break;
                case OP_SUB: LOOP A[l] = A[l] - B[l]; END1 break;
                case OP_MUL: LOOP A[l] = A[l] * B[l]; END1 break;
                default: LOOP A[l] = bin_s(op, A[l], B[l]); END1 break;
                }
            }
            } break;
        default: {
            if (op > OP_INVSQRT) return sp;
            int a = sp - 1;
            if (su[a]) {
                if (op == OP_RAND) { mat_slot(a, act, na); float *A = bst[a]; LOOP A[l] = un_s(op, A[l]); END1 }   /* rand per lane */
                else sv_[a] = un_s(op, sv_[a]);
                break;
            }
            float *A = bst[a];
            switch (op) {
            case OP_SIN: LOOP A[l] = m_sin(FIN(A[l])); END1 break;
            case OP_COS: LOOP A[l] = m_cos(FIN(A[l])); END1 break;
            case OP_NEG: LOOP A[l] = -A[l]; END1 break;
            case OP_SQR: LOOP A[l] = A[l] * A[l]; END1 break;
            case OP_ABS: LOOP A[l] = m_fabs(A[l]); END1 break;
            default: LOOP A[l] = un_s(op, A[l]); END1 break;
            }
            } break;
        }
    }
    return sp;
}
void vm_run_batch(const u8 *code, const float *v, const VMEnv *env, const VMBatch *b, int nlanes, const u8 *varying) {
    for (int i = 0; i < 2048; i++) bb_slot[i] = -1;       /* var -> lane slot map */
    for (int i = 0; i < b->nlane; i++) { bb_slot[b->var[i]] = (s16)i; vu[i] = !varying[i]; vval[i] = v[b->var[i]]; }
    bb_info = b; bb_v = v; bb_K = env->consts; bb_env = env; bb_nl = nlanes;
    static u8 all[VM_MAX_LANES];
    for (int i = 0; i < nlanes; i++) all[i] = (u8)i;
    const u8 *end = code; while (*end != OP_END) end += 1 + op_args(*end);
    bexec(code, end, all, nlanes, 1, 0);
    for (int i = 0; i < b->nlane; i++) mat_var(i);        /* callers read every lane */
}
