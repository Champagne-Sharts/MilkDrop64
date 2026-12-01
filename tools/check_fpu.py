#!/usr/bin/env python3
"""Fail if the ELF uses odd FPU registers in arithmetic (illegal in FR=0 mode on the VR4300)
or any double-precision arithmetic."""
import sys, subprocess, re
elf = sys.argv[1]
dis = subprocess.run(["llvm-objdump", "-d", "--no-show-raw-insn", elf], capture_output=True, text=True).stdout
ALLOW = {"lwc1", "swc1", "ldc1", "sdc1", "mtc1", "mfc1", "ctc1", "cfc1"}
bad, dbl = [], []
for line in dis.splitlines():
    m = re.match(r"\s*([0-9a-f]+):\s+(\S+)\s*(.*)", line)
    if not m: continue
    op, args = m.group(2), m.group(3)
    if op in ALLOW: continue
    regs = re.findall(r"\$f(\d+)", args)
    if any(int(r) & 1 for r in regs): bad.append(line.strip())
    if re.search(r"\.d\b", op) and not op.startswith("cvt.s.d"): dbl.append(line.strip())
for b in bad[:20]: print("ODD FPR:", b)
for d in dbl[:20]: print("DOUBLE:", d)
if bad or dbl:
    print("check_fpu: FAILED (%d odd-register, %d double ops)" % (len(bad), len(dbl))); sys.exit(1)
print("check_fpu: ok")
