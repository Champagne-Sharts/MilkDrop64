ENTRY(_start)
PHDRS { image PT_LOAD FLAGS(7); }
SECTIONS
{
    . = 0x80000400;
    .text : {
        *(.text.entry)
        *(.text.hot.1)
        *(.text.hot.2)
        *(.text.hot.3)
        *(.text.hot.4)
        *(.text .text.*)
    } :image
    .rodata : { *(.rodata .rodata.* .srodata*) } :image
    .data : { *(.data .data.* .sdata .sdata.*) } :image
    . = ALIGN(16);
    __image_end = .;
    .bss (NOLOAD) : {
        __bss_start = .;
        *(.sbss .sbss.* .bss .bss.* COMMON)
        . = ALIGN(16);
        __bss_end = .;
    } :image
    /DISCARD/ : { *(.MIPS.abiflags) *(.reginfo) *(.comment) *(.pdr) *(.gnu.attributes) *(.mdebug*) }
}
