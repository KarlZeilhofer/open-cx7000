ENTRY(cx7000_seed_cycle)
PHDRS { code PT_LOAD FLAGS(5); }
SECTIONS
{
    .text 0 : { KEEP(*(.text.seed)) *(.text .text.* .rodata .rodata.*) . = ALIGN(4); } :code
    ASSERT(cx7000_seed_data_base == 0xc0, "seed PLC data slot moved")
    ASSERT(SIZEOF(.text) < 0x10000, "seed PLC glue overlaps the sketch module")
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.note*) *(.comment) *(.ARM.attributes) }
    .unmapped : { *(*) } :NONE
    ASSERT(SIZEOF(.unmapped) == 0, "unexpected seed PLC sections")
}
