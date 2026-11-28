ENTRY(cx7000_plc_entry)
PHDRS { code PT_LOAD FLAGS(5); }
SECTIONS
{
    .text 0x1588 :
    {
        KEEP(*(.text.plc_entry))
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = 0x1a4;
        KEEP(*(.plc_data_pointer))
    } :code
    ASSERT(cx7000_data_pointer - ((cx7000_data_load + 4) & ~3) == 0x198,
           "invalid resident PLC data pointer offset")
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.note*) *(.comment) *(.ARM.attributes) }
    .unmapped : { *(*) } :NONE
    ASSERT(SIZEOF(.unmapped) == 0, "the reference cannot load additional sections")
}
