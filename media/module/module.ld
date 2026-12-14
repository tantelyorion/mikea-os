OUTPUT_FORMAT(elf64-x86-64)
ENTRY(media_entry)

SECTIONS
{
    . = 0x04000000;

    .header : { KEEP(*(.media_header)) }
    .text   ALIGN(16)   : { *(.text .text.*) *(.init) *(.fini) }
    .rodata ALIGN(4096) : { *(.rodata .rodata.*) }
    .data   ALIGN(4096) : {
        *(.data.rel.ro .data.rel.ro.*)
        *(.data .data.*)
        *(.got .got.plt)
        *(.tdata .tdata.*)
        __image_end = .;
    }
    .bss ALIGN(4096) : {
        *(.tbss .tbss.*)
        *(.bss .bss.*) *(COMMON)
        __bss_end = .;
    }

    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
