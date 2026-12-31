// A little of every kind of instruction, for single steps. x0: a number, x1: memory of 64 bytes
    .text
    .global walk, walk_end, stop_here, walk_word
    .type walk, %function
    .p2align 4
walk:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x9, x0
    cbz x9, 9f
    cbnz x9, 1f
    nop
1:  tbz w9, #0, 9f
    tbnz w9, #0, 2f
    nop
2:  cmp x9, #5
    b.ne 9f
    b.eq 3f
    nop
3:  adr x10, walk_word
    ldr x11, [x10]
    ldr x12, walk_word
    ldrsw x13, walk_word + 8
    ldr w14, walk_word + 8
    ldr q0, walk_word
    fmov x15, d0
    adrp x10, walk_word
    add x10, x10, :lo12:walk_word
    ldr x10, [x10]
    str x11, [x1]
    ldr x2, [x1], #8
    stp x11, x12, [x1, #8]
    dup v1.4s, w9
    add v1.4s, v1.4s, v1.4s
    umov w3, v1.s[2]
    bl 5f
    adr x16, 6f
    br x16
    nop
5:  add x4, x3, #1
    ret
6:  adr x17, 5b
    blr x17
    mrs x5, tpidr_el0
    msr tpidr_el0, x5
    mov x5, #0
    mov x8, #172            // getpid
    svc #0
    cmp x0, #0
    cset x6, gt
    mov x0, #-1
    mov x8, #57             // close(-1)
    svc #0
    mov x7, x0
    adds x9, x9, x9
    csel x9, x9, xzr, hi
    b 8f
9:  mov x7, #1
8:  mov x0, #7
    ldp x29, x30, [sp], #16
    ret
walk_end:
    nop
    .p2align 4
walk_word:
    .quad 0x1122334455667788
    .word 0xfffffff0
    .word 0

    .global stop_here
    .type stop_here, %function
    .p2align 4
stop_here:
    add x0, x0, #1
    lsl x0, x0, #1
    ret
