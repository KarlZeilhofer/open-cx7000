ENTRY(cx7000_module_entry)
PHDRS { module PT_LOAD FLAGS(7); }
SECTIONS
{
    . = 0;
    .cx7000_header :
    {
        BYTE(0x43) BYTE(0x58) BYTE(0x37) BYTE(0x4d)
        BYTE(0x4f) BYTE(0x44) BYTE(0x30) BYTE(0x31)
        LONG(80) LONG(0) LONG(cx7000_module_entry & ~1)
        LONG(__sketch_data_start) LONG(__sketch_data_end - __sketch_data_start) LONG(0)
        LONG(__sketch_bss_start) LONG(__sketch_bss_end - __sketch_bss_start)
        LONG(0) LONG(0)
        LONG(__init_array_start) LONG((__init_array_end - __init_array_start) / 4)
        LONG(0) LONG(0) LONG(0) LONG(0) LONG(0) LONG(0)
    } :module
    ASSERT(SIZEOF(.cx7000_header) == 80, "invalid custom module header size")
    .text ALIGN(4) :
    {
        KEEP(*(.text.module_entry))
        *(.text .text.*)
        *(.rodata .rodata.*)
    } :module
    . = ALIGN(8);
    .data :
    {
        __sketch_data_start = .;
        __sketch_got_origin = .;
        *(.data .data.*)
        . = ALIGN(4);
        __sketch_got_start = .;
        *(.got .got.*)
        __sketch_got_end = .;
    } :module
    .cx_retain_request ALIGN(4) :
    {
        __sketch_retain_start = .;
        KEEP(*(.cx_retain_request))
        __sketch_retain_end = .;
    } :module
    .cx_exports ALIGN(4) :
    {
        __sketch_exports_start = .;
        KEEP(*(.cx_exports))
        __sketch_exports_end = .;
    } :module
    .init_array ALIGN(4) :
    {
        __init_array_start = .;
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*))) KEEP(*(.init_array))
        __init_array_end = .;
        . = ALIGN(8);
        __sketch_data_end = .;
    } :module
    . = ALIGN(8);
    .bss (NOLOAD) : { __sketch_bss_start = .; *(.bss .bss.* COMMON) . = ALIGN(8); __sketch_bss_end = .; } :module
    . = ALIGN(8);
    ASSERT(__sketch_bss_end <= 0xf0000, "custom program exceeds the verified module arena")
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.note*) *(.fini_array*) *(.comment) *(.ARM.attributes) *(.gnu.attributes) *(.debug*) *(.zdebug*) *(.stab*) }
    .unmapped : { *(*) } :NONE
    ASSERT(SIZEOF(.unmapped) == 0, "custom program contains unsupported ELF sections")
}
