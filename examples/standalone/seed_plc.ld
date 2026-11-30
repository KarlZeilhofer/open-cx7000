ENTRY(cx7000_seed_cycle)
PHDRS { code PT_LOAD FLAGS(5); }
SECTIONS
{
    .text 0 : { KEEP(*(.text.seed)) } :code
    ASSERT(SIZEOF(.text) == 0xc4, "seed PLC glue layout changed")
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.note*) *(.comment) *(.ARM.attributes) }
    .unmapped : { *(*) } :NONE
    ASSERT(SIZEOF(.unmapped) == 0, "unexpected seed PLC sections")
}
