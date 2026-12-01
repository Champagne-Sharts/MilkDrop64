#!/bin/sh
# Build MilkDrop64: preset bank, N64 ROM (emulator stub + optional libdragon-IPL3 hardware build), PC harness.
set -e
cd "$(dirname "$0")"
mkdir -p build
CFLAGS="--target=mips-unknown-none-elf -mcpu=mips2 -mabi=32 -mfp32 -mno-odd-spreg -mhard-float -mno-abicalls -fno-pic -G0 -O2 \
 -mno-check-zero-division -ffreestanding -fno-builtin -fno-math-errno -fno-strict-aliasing -fomit-frame-pointer \
 -Wall -Wno-unused-function -Wdouble-promotion -Werror=double-promotion -Isrc $EXTRA_CFLAGS"
ASFLAGS="--target=mips-unknown-none-elf -mcpu=mips3 -mabi=32 -mno-abicalls -fno-pic -G0"

python3 tools/milkc.py --header src/vm_gen.h
python3 tools/mkfont.py src/font_gen.h >/dev/null
python3 tools/rspasm.py rsp/selftest.S --header src/rsp_selftest_ucode.h --name rsp_selftest >/dev/null
# MD2_DIR: folder with MilkDrop 2 .milk files (set 1); exclusions in presets_md2_exclude.txt
# MD1_DIR: MilkDrop 1.04b presets not already in MilkDrop 2 (set 2, after set 1 so MD2 numbers stay put);
#          exclusions in presets_md1_exclude.txt. Defaults to presets_md1 whenever MD2_DIR is given.
if [ -n "$MD2_DIR" ] && [ -d "$MD2_DIR" ]; then
  MD1_DIR=${MD1_DIR:-presets_md1}
  MD1_ARGS=""
  [ -d "$MD1_DIR" ] && MD1_ARGS="--set 2 $MD1_DIR"
  python3 tools/milkc.py -o build/bank.bin --exclude presets_md2_exclude.txt --exclude presets_md1_exclude.txt --flashing presets_flashing.txt \
    --set 0 presets --set 1 "$MD2_DIR" "$MD2_DIR/affected" $MD1_ARGS
else
  python3 tools/milkc.py -o build/bank.bin --flashing presets_flashing.txt --set 0 presets
fi

OBJS=""
for f in src/mathf.c src/libc.c src/rdp.c src/vm.c src/engine.c src/audio.c src/vru.c src/hud.c src/rsp_selftest.c src/cpubench.c src/${APP:-app}.c n64/hw.c; do
  o=build/$(basename $f .c).o
  clang $CFLAGS -c $f -o $o
  OBJS="$OBJS $o"
done
clang $ASFLAGS -c n64/crt0.S -o build/crt0.o
clang $ASFLAGS -c n64/boot.S -o build/boot.o
ld.lld -m elf32btsmip -z max-page-size=16 -T n64/n64.ld -o build/md64.elf build/crt0.o $OBJS
llvm-objcopy -O binary --only-section=.text --only-section=.rodata --only-section=.data build/md64.elf build/image.bin
llvm-objcopy --strip-all build/md64.elf build/md64_stripped.elf
llvm-objcopy -O binary --only-section=.text build/boot.o build/boot.bin
python3 tools/check_fpu.py build/md64.elf
llvm-nm -n -S build/md64.elf > build/md64.sym
BSS_END=$(grep -i " __bss_end$" build/md64.sym | cut -d' ' -f1)
python3 -c "import sys; e=int('$BSS_END',16); assert e < 0x80180000, 'BSS overlaps framebuffers: %x'%e; print('image end ok: bss_end=0x%x'%e)"
python3 tools/mkrom.py build/${ROM:-MilkDrop64}.z64 build/image.bin build/md64_stripped.elf build/boot.bin build/bank.bin
if [ -f build/donor_ipl3.bin ]; then
  python3 tools/mkrom.py build/${ROM:-MilkDrop64}_libdragon_boot.z64 build/image.bin build/md64_stripped.elf build/boot.bin build/bank.bin --donor build/donor_ipl3.bin
fi
[ -z "$APP" ] && make -s -f Makefile.host
true
