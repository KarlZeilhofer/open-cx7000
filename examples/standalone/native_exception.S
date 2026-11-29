.syntax unified
.thumb
#ifdef CX7000_NATIVE_EXCEPTION_TEST
.cpu cortex-a15
#else
.cpu cortex-m7
#endif
.fpu fpv5-d16
.text
.align 2
.global cx7000_native_protected_call
.hidden cx7000_native_protected_call
.type cx7000_native_protected_call,%function
.thumb_func
cx7000_native_protected_call:
    stmia r0, {r4-r11}
    str sp, [r0, #32]
    str lr, [r0, #36]
#ifndef CX7000_NATIVE_EXCEPTION_TEST
    mrs r3, control
    str r3, [r0, #40]
    mrs r3, primask
    str r3, [r0, #44]
    mrs r3, basepri
    str r3, [r0, #48]
    mrs r3, faultmask
    str r3, [r0, #52]
#endif
    vmrs r3, fpscr
    str r3, [r0, #56]
    add r3, r0, #64
    vstmia r3, {d8-d15}
    mov r4, r0
    mov r3, r1
    mov r0, r2
    blx r3
    mov r12, r4
    ldr lr, [r12, #36]
    ldmia r12, {r4-r11}
    movs r0, #0
    bx lr
.size cx7000_native_protected_call,.-cx7000_native_protected_call

.align 2
.global cx7000_native_protected_abort
.hidden cx7000_native_protected_abort
.type cx7000_native_protected_abort,%function
.thumb_func
cx7000_native_protected_abort:
#ifndef CX7000_NATIVE_EXCEPTION_TEST
    cpsid i
#endif
    mov r12, r0
    add r2, r12, #64
    vldmia r2, {d8-d15}
    ldr r2, [r12, #56]
    vmsr fpscr, r2
#ifndef CX7000_NATIVE_EXCEPTION_TEST
    ldr r2, [r12, #40]
    msr control, r2
    isb
    ldr r2, [r12, #48]
    msr basepri, r2
    ldr r2, [r12, #52]
    msr faultmask, r2
#endif
    ldr r2, [r12, #32]
    mov sp, r2
    ldr lr, [r12, #36]
    ldr r2, [r12, #44]
    ldmia r12, {r4-r11}
    mov r0, r1
#ifndef CX7000_NATIVE_EXCEPTION_TEST
    msr primask, r2
    isb
#endif
    bx lr
.size cx7000_native_protected_abort,.-cx7000_native_protected_abort
.section .note.GNU-stack,"",%progbits
