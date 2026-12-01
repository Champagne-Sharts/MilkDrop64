#!/usr/bin/env python3
"""rspasm: small two-pass assembler for N64 RSP microcode (MilkDrop64).

Syntax
  .text / .data           switch section (IMEM / DMEM, both start at 0)
  .org N  .align N  .word a,b  .half a,b  .byte a,b  .space N   NAME = expr  (.equ NAME, expr)
  label:                  labels are byte addresses in their section
  ; or # or //            comments
Scalar registers: $0..$31, $zero $at $a0-$a3 $t0-$t9 $s0-$s8 $k0 $k1 $gp $sp $fp $ra
  ($v0/$v1 are VECTOR registers here: use $2/$3 for the scalar ones)
Vector registers: $v0..$v31. Element selectors:
  compute ops:  $v3        whole vector        $v3[N]   broadcast lane N (0..7)
                $v3[0q] [1q] [0h] [1h] [2h] [3h]          $v3[eN]  raw e field (0..15)
  loads/stores: lqv $v1[E], OFF($base)   E = byte element 0..15, OFF in bytes (multiple of size)
  mfc2/mtc2:    mfc2 $t0, $v1[E]         E = byte element
  divide unit:  vrcp $vD[de], $vT[n]     de = destination lane, n = source lane
  vsar $vD, ACC_H|ACC_M|ACC_L
  cfc2/ctc2 $t0, VCO|VCC|VCE
  mfc0/mtc0 $t0, $cN    (N = 0..15: SP regs 0-7, DP regs 8-15)
Pseudo: nop, li, la, move, b, beqz, bnez
Outputs: --imem file --dmem file --header file.h (C arrays + DMEM/IMEM symbol #defines, prefix --name)
"""
import sys, re, argparse

SREG = {'zero': 0, 'at': 1, 'a0': 4, 'a1': 5, 'a2': 6, 'a3': 7,
        't0': 8, 't1': 9, 't2': 10, 't3': 11, 't4': 12, 't5': 13, 't6': 14, 't7': 15,
        's0': 16, 's1': 17, 's2': 18, 's3': 19, 's4': 20, 's5': 21, 's6': 22, 's7': 23,
        't8': 24, 't9': 25, 'k0': 26, 'k1': 27, 'gp': 28, 'sp': 29, 'fp': 30, 's8': 30, 'ra': 31}

R3 = {'add': 0x20, 'addu': 0x21, 'sub': 0x22, 'subu': 0x23, 'and': 0x24, 'or': 0x25, 'xor': 0x26, 'nor': 0x27,
      'slt': 0x2A, 'sltu': 0x2B}
SHIFT = {'sll': 0, 'srl': 2, 'sra': 3}
SHIFTV = {'sllv': 4, 'srlv': 6, 'srav': 7}
IMM = {'addi': 0x08, 'addiu': 0x09, 'slti': 0x0A, 'sltiu': 0x0B, 'andi': 0x0C, 'ori': 0x0D, 'xori': 0x0E}
MEM = {'lb': 0x20, 'lh': 0x21, 'lw': 0x23, 'lbu': 0x24, 'lhu': 0x25, 'sb': 0x28, 'sh': 0x29, 'sw': 0x2B}
BR2 = {'beq': 4, 'bne': 5}
BR1 = {'blez': 6, 'bgtz': 7}
REGIMM = {'bltz': 0, 'bgez': 1, 'bltzal': 0x10, 'bgezal': 0x11}
VOPS = {'vmulf': 0x00, 'vmulu': 0x01, 'vmudl': 0x04, 'vmudm': 0x05, 'vmudn': 0x06, 'vmudh': 0x07,
        'vmacf': 0x08, 'vmacu': 0x09, 'vmadl': 0x0C, 'vmadm': 0x0D, 'vmadn': 0x0E, 'vmadh': 0x0F,
        'vadd': 0x10, 'vsub': 0x11, 'vabs': 0x13, 'vaddc': 0x14, 'vsubc': 0x15,
        'vlt': 0x20, 'veq': 0x21, 'vne': 0x22, 'vge': 0x23, 'vcl': 0x24, 'vch': 0x25, 'vcr': 0x26, 'vmrg': 0x27,
        'vand': 0x28, 'vnand': 0x29, 'vor': 0x2A, 'vnor': 0x2B, 'vxor': 0x2C, 'vnxor': 0x2D}
VDIV = {'vrcp': 0x30, 'vrcpl': 0x31, 'vrcph': 0x32, 'vmov': 0x33, 'vrsq': 0x34, 'vrsql': 0x35, 'vrsqh': 0x36}
VLS = {'bv': (0, 1), 'sv': (1, 2), 'lv': (2, 4), 'dv': (3, 8), 'qv': (4, 16), 'rv': (5, 16), 'pv': (6, 8),
       'uv': (7, 8), 'hv': (8, 16), 'tv': (11, 16)}
ESEL = {'0q': 2, '1q': 3, '0h': 4, '1h': 5, '2h': 6, '3h': 7}


class AsmError(Exception):
    pass


class Asm:
    def __init__(self):
        self.syms = {}
        self.sec_of = {}

    def ev(self, s, final):
        s = s.strip()
        if not s:
            raise AsmError('empty expression')
        def rep(m):
            n = m.group(0)
            if n[0].isdigit():
                return str(int(n, 0))
            if n in self.syms:
                return str(self.syms[n])
            if final:
                raise AsmError('undefined symbol ' + n)
            return '0'
        e = re.sub(r'0[xX][0-9a-fA-F]+|[0-9]+|[A-Za-z_.][A-Za-z_0-9.]*', rep, s)
        if not re.fullmatch(r'[0-9+\-*/%()<>&|^~ ]*', e):
            raise AsmError('bad expression ' + s)
        e = e.replace('/', '//')
        return int(eval(e, {'__builtins__': {}}))

    @staticmethod
    def sreg(t):
        t = t.strip()
        if not t.startswith('$'):
            raise AsmError('expected register: ' + t)
        n = t[1:]
        if n.isdigit() and int(n) < 32:
            return int(n)
        if n in SREG:
            return SREG[n]
        raise AsmError('bad scalar register ' + t)

    @staticmethod
    def vreg(t):
        m = re.fullmatch(r'\$v(\d+)(?:\[([^\]]+)\])?', t.strip())
        if not m or int(m.group(1)) > 31:
            raise AsmError('bad vector register ' + t)
        return int(m.group(1)), m.group(2)

    def vsel(self, sel, final):
        if sel is None:
            return 0
        sel = sel.strip()
        if sel in ESEL:
            return ESEL[sel]
        if sel.startswith('e'):
            return self.ev(sel[1:], final) & 15
        n = self.ev(sel, final)
        if not 0 <= n <= 7:
            raise AsmError('lane must be 0..7')
        return 8 + n

    def split_ops(self, s):
        out, depth, cur = [], 0, ''
        for ch in s:
            if ch == ',' and depth == 0:
                out.append(cur.strip()); cur = ''
                continue
            if ch in '([':
                depth += 1
            if ch in ')]':
                depth -= 1
            cur += ch
        if cur.strip():
            out.append(cur.strip())
        return out

    def memop(self, t, final):
        m = re.fullmatch(r'(.*)\((\$\w+)\)', t.strip())
        if not m:
            raise AsmError('expected off($reg): ' + t)
        off = self.ev(m.group(1), final) if m.group(1).strip() else 0
        return off, self.sreg(m.group(2))

    def size_of(self, mn, ops):
        if mn == 'li' or mn == 'la':
            return 8
        return 4

    def encode(self, mn, ops, addr, final):
        o = ops
        def imm16(v, signed=True):
            if final:
                if signed and not -32768 <= v <= 32767 and not (0 <= v <= 0xFFFF and mn in ('ori', 'andi', 'xori')):
                    raise AsmError('immediate out of range: %d' % v)
            return v & 0xFFFF
        def btarget(lab):
            t = self.ev(lab, final)
            off = (t - (addr + 4)) >> 2
            if final and not -32768 <= off <= 32767:
                raise AsmError('branch out of range')
            return off & 0xFFFF
        if mn == 'nop':
            return [0]
        if mn in R3:
            return [(self.sreg(o[1]) << 21) | (self.sreg(o[2]) << 16) | (self.sreg(o[0]) << 11) | R3[mn]]
        if mn in SHIFT:
            return [(self.sreg(o[1]) << 16) | (self.sreg(o[0]) << 11) | ((self.ev(o[2], final) & 31) << 6) | SHIFT[mn]]
        if mn in SHIFTV:
            return [(self.sreg(o[2]) << 21) | (self.sreg(o[1]) << 16) | (self.sreg(o[0]) << 11) | SHIFTV[mn]]
        if mn == 'jr':
            return [(self.sreg(o[0]) << 21) | 0x08]
        if mn == 'jalr':
            rd, rs = (31, self.sreg(o[0])) if len(o) == 1 else (self.sreg(o[0]), self.sreg(o[1]))
            return [(rs << 21) | (rd << 11) | 0x09]
        if mn == 'break':
            return [0x0D]
        if mn in IMM:
            return [(IMM[mn] << 26) | (self.sreg(o[1]) << 21) | (self.sreg(o[0]) << 16) | imm16(self.ev(o[2], final), mn not in ('andi', 'ori', 'xori'))]
        if mn == 'lui':
            return [(0x0F << 26) | (self.sreg(o[0]) << 16) | (self.ev(o[1], final) & 0xFFFF)]
        if mn in MEM:
            off, base = self.memop(o[1], final)
            return [(MEM[mn] << 26) | (base << 21) | (self.sreg(o[0]) << 16) | imm16(off)]
        if mn in ('j', 'jal'):
            t = self.ev(o[0], final)
            return [((2 if mn == 'j' else 3) << 26) | ((t >> 2) & 0x3FF)]
        if mn in BR2:
            return [(BR2[mn] << 26) | (self.sreg(o[0]) << 21) | (self.sreg(o[1]) << 16) | btarget(o[2])]
        if mn in BR1:
            return [(BR1[mn] << 26) | (self.sreg(o[0]) << 21) | btarget(o[1])]
        if mn in REGIMM:
            return [(1 << 26) | (self.sreg(o[0]) << 21) | (REGIMM[mn] << 16) | btarget(o[1])]
        if mn == 'b':
            return [(4 << 26) | btarget(o[0])]
        if mn == 'beqz':
            return [(4 << 26) | (self.sreg(o[0]) << 21) | btarget(o[1])]
        if mn == 'bnez':
            return [(5 << 26) | (self.sreg(o[0]) << 21) | btarget(o[1])]
        if mn == 'move':
            return [(self.sreg(o[1]) << 21) | (self.sreg(o[0]) << 11) | 0x21]
        if mn in ('li', 'la'):
            rt = self.sreg(o[0]); v = self.ev(o[1], final) & 0xFFFFFFFF
            return [(0x0F << 26) | (rt << 16) | (v >> 16), (0x0D << 26) | (rt << 21) | (rt << 16) | (v & 0xFFFF)]
        if mn in ('mfc0', 'mtc0'):
            m = re.fullmatch(r'\$c(\d+)', o[1].strip())
            if not m:
                raise AsmError('expected $cN')
            return [(0x10 << 26) | ((0 if mn == 'mfc0' else 4) << 21) | (self.sreg(o[0]) << 16) | ((int(m.group(1)) & 15) << 11)]
        if mn in ('mfc2', 'mtc2'):
            v, sel = self.vreg(o[1]); e = self.ev(sel, final) if sel else 0
            return [(0x12 << 26) | ((0 if mn == 'mfc2' else 4) << 21) | (self.sreg(o[0]) << 16) | (v << 11) | ((e & 15) << 7)]
        if mn in ('cfc2', 'ctc2'):
            cr = {'VCO': 0, 'VCC': 1, 'VCE': 2}[o[1].strip().upper()]
            return [(0x12 << 26) | ((2 if mn == 'cfc2' else 6) << 21) | (self.sreg(o[0]) << 16) | (cr << 11)]
        if mn in VOPS:
            vd, _ = self.vreg(o[0]); vs, _ = self.vreg(o[1]); vt, sel = self.vreg(o[2])
            return [(0x12 << 26) | (1 << 25) | (self.vsel(sel, final) << 21) | (vt << 16) | (vs << 11) | (vd << 6) | VOPS[mn]]
        if mn == 'vsar':
            vd, _ = self.vreg(o[0]); e = {'ACC_H': 8, 'ACC_M': 9, 'ACC_L': 10}[o[1].strip().upper()]
            return [(0x12 << 26) | (1 << 25) | (e << 21) | (vd << 6) | 0x1D]
        if mn == 'vnop':
            return [(0x12 << 26) | (1 << 25) | 0x37]
        if mn in VDIV:
            vd, de = self.vreg(o[0]); vt, sel = self.vreg(o[1])
            de = self.ev(de, final) & 7 if de else 0
            return [(0x12 << 26) | (1 << 25) | (self.vsel(sel, final) << 21) | (vt << 16) | (de << 11) | (vd << 6) | VDIV[mn]]
        if len(mn) == 3 and mn[0] in 'ls' and mn[1:] in VLS:
            sub, size = VLS[mn[1:]]
            vt, sel = self.vreg(o[0]); e = self.ev(sel, final) & 15 if sel else 0
            off, base = self.memop(o[1], final)
            if final and (off % size or not -64 <= off // size <= 63):
                raise AsmError('vector offset %d not a multiple of %d in range' % (off, size))
            return [((0x32 if mn[0] == 'l' else 0x3A) << 26) | (base << 21) | (vt << 16) | (sub << 11) | (e << 7) | ((off // size) & 0x7F)]
        raise AsmError('unknown instruction ' + mn)

    def assemble(self, text):
        lines = text.split('\n')
        for final in (False, True):
            sec = {'text': bytearray(), 'data': bytearray()}
            pos = {'text': 0, 'data': 0}
            cur = 'text'
            def emit(b):
                p = pos[cur]; buf = sec[cur]
                if len(buf) < p + len(b):
                    buf.extend(b'\0' * (p + len(b) - len(buf)))
                buf[p:p + len(b)] = b; pos[cur] = p + len(b)
            for ln, raw in enumerate(lines, 1):
                line = re.split(r';|#|//', raw, maxsplit=1)[0].strip()
                try:
                    while True:
                        m = re.match(r'([A-Za-z_.][\w.]*)\s*:(.*)', line)
                        if not m:
                            break
                        name = m.group(1)
                        if not final and name in self.syms and self.sec_of.get(name) != 'equ':
                            raise AsmError('duplicate label ' + name)
                        self.syms[name] = pos[cur]; self.sec_of[name] = cur
                        line = m.group(2).strip()
                    if not line:
                        continue
                    m = re.fullmatch(r'([A-Za-z_][\w]*)\s*=\s*(.+)', line)
                    if m:
                        self.syms[m.group(1)] = self.ev(m.group(2), final); self.sec_of[m.group(1)] = 'equ'
                        continue
                    parts = line.split(None, 1)
                    mn = parts[0].lower(); ops = self.split_ops(parts[1]) if len(parts) > 1 else []
                    if mn in ('.text', '.data'):
                        cur = mn[1:]; continue
                    if mn == '.equ':
                        self.syms[ops[0]] = self.ev(ops[1], final); self.sec_of[ops[0]] = 'equ'; continue
                    if mn == '.org':
                        pos[cur] = self.ev(ops[0], final); continue
                    if mn == '.align':
                        a = self.ev(ops[0], final)
                        while pos[cur] % a:
                            emit(b'\0')
                        continue
                    if mn == '.space':
                        emit(b'\0' * self.ev(ops[0], final)); continue
                    if mn in ('.word', '.half', '.byte'):
                        n = {'.word': 4, '.half': 2, '.byte': 1}[mn]
                        for x in ops:
                            emit((self.ev(x, final) & ((1 << (8 * n)) - 1)).to_bytes(n, 'big'))
                        continue
                    if cur != 'text':
                        raise AsmError('instruction outside .text')
                    words = self.encode(mn, ops, pos[cur], final)
                    for w in words:
                        emit((w & 0xFFFFFFFF).to_bytes(4, 'big'))
                except AsmError as e:
                    raise AsmError('line %d: %s\n    %s' % (ln, e, raw.strip()))
                except (KeyError, IndexError, ValueError) as e:
                    raise AsmError('line %d: bad operands (%s)\n    %s' % (ln, e, raw.strip()))
            if len(sec['text']) > 4096 or len(sec['data']) > 4096:
                raise AsmError('section too large: text %d data %d' % (len(sec['text']), len(sec['data'])))
        return bytes(sec['text']), bytes(sec['data'])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src')
    ap.add_argument('--imem'); ap.add_argument('--dmem'); ap.add_argument('--header'); ap.add_argument('--name', default='ucode')
    a = ap.parse_args()
    asm = Asm()
    try:
        text, data = asm.assemble(open(a.src).read())
    except AsmError as e:
        sys.exit('%s: %s' % (a.src, e))
    if a.imem:
        open(a.imem, 'wb').write(text)
    if a.dmem:
        open(a.dmem, 'wb').write(data)
    if a.header:
        def arr(name, b):
            b = b + b'\0' * (-len(b) % 8)
            words = [int.from_bytes(b[i:i + 4], 'big') for i in range(0, len(b), 4)]
            s = 'static const u32 %s[%d] __attribute__((aligned(16))) = {\n' % (name, max(len(words), 2))
            for i in range(0, len(words), 6):
                s += '    ' + ', '.join('0x%08x' % w for w in words[i:i + 6]) + ',\n'
            if not words:
                s += '    0, 0\n'
            return s + '};\n'
        N = a.name
        out = '/* generated by tools/rspasm.py from %s - do not edit */\n' % a.src
        out += arr(N + '_text', text) + arr(N + '_data', data)
        out += '#define %s_TEXT_SIZE %d\n#define %s_DATA_SIZE %d\n' % (N.upper(), len(text), N.upper(), len(data))
        for k in sorted(asm.syms):
            if asm.sec_of.get(k) in ('data', 'text') and not k.startswith('.'):
                out += '#define %s_%s_%s 0x%03x\n' % (N.upper(), 'D' if asm.sec_of[k] == 'data' else 'T', k.upper(), asm.syms[k])
        open(a.header, 'w').write(out)
    print('%s: text %d bytes, data %d bytes' % (a.src, len(text), len(data)))


if __name__ == '__main__':
    main()
