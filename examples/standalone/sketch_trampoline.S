.syntax unified
.thumb
.section .text.plc_entry, "ax", %progbits
.global cx7000_plc_entry
.thumb_func
cx7000_plc_entry:
.Lentry_base:
    orr.w lr, lr, #1
    push.w {r0-r3, r12, lr}
.global cx7000_data_load
cx7000_data_load:
    ldr.w r0, [pc, #0x198]
    adr.w r1, .Lentry_base
    movw r2, #0x1588
    sub r1, r1, r2
    add.w r1, r1, #0x10000
    ldr r2, [r1, #16]
    add r2, r1
    orr r2, r2, #1
    blx r2
    pop.w {r0-r3, r12, pc}
.section .plc_data_pointer, "a", %progbits
.balign 4
.global cx7000_data_pointer
cx7000_data_pointer:
    .word 0x0005e6a4
