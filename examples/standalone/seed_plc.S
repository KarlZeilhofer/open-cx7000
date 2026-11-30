.syntax unified
.thumb
.section .text.seed, "ax", %progbits

.org 0x08
.global cx7000_seed_initialize
.thumb_func
cx7000_seed_initialize:
    ldr.w r0, cx7000_seed_data_base
    cbz r0, 1f
    // Install MAIN at the pointer slot advertised in the POU descriptor.
    ldr r1, =0x5f148
    adr.w r2, cx7000_seed_cycle
    orr r2, r2, #1
    str r2, [r0, r1]
    // The full reserved output image starts at zero.
    ldr r1, =0x90000
    add r0, r0, r1
    mov.w r1, #0x4000
    movs r2, #0
2:  str r2, [r0], #4
    subs r1, r1, #1
    bne 2b
1:  bx lr
    .ltorg

// The loader supplies separate relocated data and code bases. Its relocation
// callback receives the original {data, code} pair in r0. For a relocation to
// a new data area, r1 is nonzero and r2 points to the destination pair.
.org 0x40
.global cx7000_seed_relocate
.thumb_func
cx7000_seed_relocate:
    cbz r1, 1f
    mov r0, r2
1:  ldr r1, [r0]
    adr.w r2, cx7000_seed_data_base
    str r1, [r2]
    bx lr

.org 0x80
.global cx7000_seed_cycle
.thumb_func
cx7000_seed_cycle:
    push {r4, lr}
    ldr.w r0, cx7000_seed_data_base
    cbz r0, 1f
    ldr r4, =0x5e6a4
    add r0, r0, r4
    adr.w r1, cx7000_seed_cycle
    sub.w r1, r1, #0x80
    bic r1, r1, #1
    add.w r1, r1, #0x10000
    ldr r2, [r1, #16]
    add r2, r2, r1
    orr r2, r2, #1
    blx r2
1:  movs r0, #0
    pop {r4, pc}
    .ltorg

.org 0xc0
.global cx7000_seed_data_base
cx7000_seed_data_base:
    .word 0
